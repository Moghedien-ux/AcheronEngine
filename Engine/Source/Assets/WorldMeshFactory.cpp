#include <Acheron/Assets/WorldMeshFactory.h>
#include <algorithm>
#include <array>
#include <cmath>

namespace acheron
{
    namespace
    {
        struct Bucket
        {
            std::string name;
            std::string matName;
            std::vector<Vertex> verts;
            std::vector<u32> indices;
            bool smoothRadialNormals{ false };
            Vec3 radialCenter{ 0.0f };
            f32  radialBlend{ 0.65f };
        };

        class WorldBuilder
        {
        public:
            u32 bucket(std::string name, std::string mat)
            {
                const u32 id = static_cast<u32>(m_buckets.size());
                m_buckets.push_back(Bucket{ std::move(name), std::move(mat), {}, {}, false, Vec3::zero(), 0.65f });
                return id;
            }

            void setBucketRadialNormals(u32 bIdx, const Vec3& center, f32 blend = 0.68f) noexcept
            {
                m_buckets[bIdx].smoothRadialNormals = true;
                m_buckets[bIdx].radialCenter        = center;
                m_buckets[bIdx].radialBlend         = blend;
            }

            static f32 hash3(f32 x, f32 y, f32 z, u32 seed) noexcept
            {
                const f32 d = x * 127.1f + y * 311.7f + z * 74.7f + static_cast<f32>(seed) * 19.19f;
                const f32 s = std::sin(d) * 43758.5453f;
                return s - std::floor(s);
            }

            static f32 noise3(const Vec3& p, u32 seed) noexcept
            {
                const f32 ix = std::floor(p.x), iy = std::floor(p.y), iz = std::floor(p.z);
                const f32 fx = p.x - ix, fy = p.y - iy, fz = p.z - iz;
                const f32 ux = fx * fx * (3.0f - 2.0f * fx);
                const f32 uy = fy * fy * (3.0f - 2.0f * fy);
                const f32 uz = fz * fz * (3.0f - 2.0f * fz);
                auto h = [&](f32 dx, f32 dy, f32 dz) { return hash3(ix + dx, iy + dy, iz + dz, seed); };
                const f32 x00 = h(0,0,0) + (h(1,0,0) - h(0,0,0)) * ux;
                const f32 x10 = h(0,1,0) + (h(1,1,0) - h(0,1,0)) * ux;
                const f32 x01 = h(0,0,1) + (h(1,0,1) - h(0,0,1)) * ux;
                const f32 x11 = h(0,1,1) + (h(1,1,1) - h(0,1,1)) * ux;
                const f32 y0  = x00 + (x10 - x00) * uy;
                const f32 y1  = x01 + (x11 - x01) * uy;
                return y0 + (y1 - y0) * uz;
            }

            static f32 fbm3(Vec3 p, u32 seed) noexcept
            {
                f32 v = 0.0f, amp = 0.5f;
                for (int i = 0; i < 4; ++i)
                {
                    v += noise3(p, seed + static_cast<u32>(i * 37)) * amp;
                    p *= 2.03f;
                    amp *= 0.5f;
                }
                return v;
            }

            struct Ring
            {
                Vec3 center;
                Vec3 T{ 0, 1, 0 };
                Vec3 R{ 1, 0, 0 };
                Vec3 F{ 0, 0, 1 };
                f32 rx{ 0.5f };
                f32 rz{ 0.5f };
                f32 vCoord{ 0.0f };
                f32 fluteAmp{ 0.0f };
                u32 fluteCount{ 0 };
                f32 squircle{ 0.0f };
                Vec4 color{ 1, 1, 1, 1 };
            };

            void addLoft(u32 bIdx, const std::vector<Ring>& rings, u32 segs, bool capStart = true, bool capEnd = true, f32 uvScaleU = 2.0f)
            {
                if (rings.size() < 2 || segs < 3) return;
                auto& b = m_buckets[bIdx];
                const u32 baseV = static_cast<u32>(b.verts.size());
                const u32 stride = segs + 1;

                for (const auto& ring : rings)
                {
                    for (u32 j = 0; j <= segs; ++j)
                    {
                        const f32 u = static_cast<f32>(j) / static_cast<f32>(segs);
                        const f32 a = u * kTwoPi;
                        f32 ca = std::cos(a);
                        f32 sa = std::sin(a);
                        if (ring.squircle > 0.001f)
                        {
                            const f32 p = 1.0f - ring.squircle * 0.65f;
                            ca = (ca >= 0.0f ? 1.0f : -1.0f) * std::pow(std::abs(ca), p);
                            sa = (sa >= 0.0f ? 1.0f : -1.0f) * std::pow(std::abs(sa), p);
                        }
                        f32 radMul = 1.0f;
                        if (ring.fluteCount > 0 && ring.fluteAmp > 0.0f)
                        {
                            const f32 fl = std::cos(a * static_cast<f32>(ring.fluteCount));
                            radMul -= ring.fluteAmp * (0.5f - 0.5f * fl);
                        }
                        Vertex v{};
                        v.position = ring.center + ring.R * (ca * ring.rx * radMul) + ring.F * (sa * ring.rz * radMul);
                        v.texCoord = { u * uvScaleU, ring.vCoord };
                        v.color    = ring.color;
                        b.verts.push_back(v);
                    }
                }

                for (usize r = 0; r + 1 < rings.size(); ++r)
                {
                    for (u32 j = 0; j < segs; ++j)
                    {
                        const u32 i00 = baseV + static_cast<u32>(r) * stride + j;
                        const u32 i10 = baseV + static_cast<u32>(r + 1) * stride + j;
                        const u32 i11 = i10 + 1;
                        const u32 i01 = i00 + 1;
                        b.indices.push_back(i00); b.indices.push_back(i10); b.indices.push_back(i11);
                        b.indices.push_back(i00); b.indices.push_back(i11); b.indices.push_back(i01);
                    }
                }

                if (capStart)
                {
                    const u32 c = static_cast<u32>(b.verts.size());
                    Vertex cv{};
                    cv.position = rings.front().center;
                    cv.texCoord = { 0.5f, 0.5f };
                    cv.color    = rings.front().color;
                    b.verts.push_back(cv);
                    for (u32 j = 0; j < segs; ++j)
                    {
                        b.indices.push_back(c); b.indices.push_back(baseV + j); b.indices.push_back(baseV + j + 1);
                    }
                }
                if (capEnd)
                {
                    const u32 c = static_cast<u32>(b.verts.size());
                    Vertex cv{};
                    cv.position = rings.back().center;
                    cv.texCoord = { 0.5f, 0.5f };
                    cv.color    = rings.back().color;
                    b.verts.push_back(cv);
                    const u32 last = baseV + static_cast<u32>(rings.size() - 1) * stride;
                    for (u32 j = 0; j < segs; ++j)
                    {
                        b.indices.push_back(c); b.indices.push_back(last + j + 1); b.indices.push_back(last + j);
                    }
                }
            }

            // Displaced organic canopy / boulder sphere (smooth UV sphere deformed by 3D FBM noise!)
            void addDisplacedSphere(
                u32 bIdx,
                const Vec3& center,
                const Vec3& radii,
                u32 slices,
                u32 stacks,
                f32 noiseFreq,
                f32 noiseAmp,
                u32 seed,
                const Vec4& bottomColor,
                const Vec4& topColor,
                bool ridgedRock = false)
            {
                auto& b = m_buckets[bIdx];
                const u32 baseV = static_cast<u32>(b.verts.size());
                const u32 stride = slices + 1;

                for (u32 st = 0; st <= stacks; ++st)
                {
                    const f32 vf = static_cast<f32>(st) / static_cast<f32>(stacks);
                    const f32 phi = vf * kPi;
                    const f32 sp = std::sin(phi), cp = std::cos(phi);
                    for (u32 sl = 0; sl <= slices; ++sl)
                    {
                        const f32 uf = static_cast<f32>(sl) / static_cast<f32>(slices);
                        const f32 th = uf * kTwoPi;
                        const Vec3 dir{ sp * std::cos(th), cp, sp * std::sin(th) };
                        f32 n = fbm3(dir * noiseFreq, seed);
                        if (ridgedRock)
                        {
                            n = 1.0f - std::abs(n * 2.0f - 1.0f);
                            n = n * n;
                        }
                        const f32 disp = 1.0f + (n - 0.5f) * 2.0f * noiseAmp;
                        Vec3 local = { dir.x * radii.x * disp, dir.y * radii.y * disp, dir.z * radii.z * disp };
                        if (ridgedRock && local.y < -radii.y * 0.48f)
                        {
                            // Flat grounded base for rocks
                            local.y = -radii.y * 0.48f + (local.y + radii.y * 0.48f) * 0.2f;
                        }
                        Vertex v{};
                        v.position = center + local;
                        v.texCoord = { uf * 2.0f, vf * 2.0f };
                        const f32 colT = std::clamp(cp * 0.5f + 0.5f + (n - 0.5f) * 0.25f, 0.0f, 1.0f);
                        v.color = Vec4{
                            bottomColor.x + (topColor.x - bottomColor.x) * colT,
                            bottomColor.y + (topColor.y - bottomColor.y) * colT,
                            bottomColor.z + (topColor.z - bottomColor.z) * colT,
                            bottomColor.w + (topColor.w - bottomColor.w) * colT
                        };
                        b.verts.push_back(v);
                    }
                }

                for (u32 st = 0; st < stacks; ++st)
                {
                    for (u32 sl = 0; sl < slices; ++sl)
                    {
                        const u32 i00 = baseV + st * stride + sl;
                        const u32 i10 = baseV + (st + 1) * stride + sl;
                        const u32 i11 = i10 + 1;
                        const u32 i01 = i00 + 1;
                        b.indices.push_back(i00); b.indices.push_back(i01); b.indices.push_back(i11);
                        b.indices.push_back(i00); b.indices.push_back(i11); b.indices.push_back(i10);
                    }
                }
            }

            // Faceted flat-shaded box/block (for architectural capitals, plinths, voussoirs)
            void addOrientedBox(u32 bIdx, const Vec3& center, const Vec3& halfExtents, const Quat& rot, const Vec4& color = { 1,1,1,1 })
            {
                auto& b = m_buckets[bIdx];
                auto face = [&](Vec3 n, Vec3 u, Vec3 v) {
                    const u32 base = static_cast<u32>(b.verts.size());
                    const Vec3 p[4] = {
                        center + rot.rotate((n - u - v) * halfExtents),
                        center + rot.rotate((n - u + v) * halfExtents),
                        center + rot.rotate((n + u + v) * halfExtents),
                        center + rot.rotate((n + u - v) * halfExtents)
                    };
                    const Vec2 uv[4] = { {0,1}, {0,0}, {1,0}, {1,1} };
                    for (int i = 0; i < 4; ++i)
                    {
                        Vertex vt{};
                        vt.position = p[i];
                        vt.texCoord = uv[i];
                        vt.color    = color;
                        b.verts.push_back(vt);
                    }
                    b.indices.push_back(base + 0); b.indices.push_back(base + 1); b.indices.push_back(base + 2);
                    b.indices.push_back(base + 0); b.indices.push_back(base + 2); b.indices.push_back(base + 3);
                };
                face({ 0, 0,-1}, { 1, 0, 0}, { 0, 1, 0});
                face({ 0, 0, 1}, {-1, 0, 0}, { 0, 1, 0});
                face({-1, 0, 0}, { 0, 0,-1}, { 0, 1, 0});
                face({ 1, 0, 0}, { 0, 0, 1}, { 0, 1, 0});
                face({ 0, 1, 0}, { 1, 0, 0}, { 0, 0, 1});
                face({ 0,-1, 0}, { 1, 0, 0}, { 0, 0,-1});
            }

            std::unique_ptr<Mesh> finalize(const std::string& meshName)
            {
                auto mesh = std::make_unique<Mesh>(meshName);
                std::vector<Vertex> allV;
                std::vector<u32> allI;
                std::vector<SubMesh> subs;

                for (u32 slot = 0; slot < static_cast<u32>(m_buckets.size()); ++slot)
                {
                    auto& b = m_buckets[slot];
                    if (b.indices.empty()) continue;
                    Mesh tmp(b.name);
                    tmp.setGeometry(b.verts, b.indices);
                    tmp.calculateNormals();
                    tmp.calculateTangents();

                    const u32 vOff = static_cast<u32>(allV.size());
                    const u32 iSt  = static_cast<u32>(allI.size());
                    allV.insert(allV.end(), tmp.vertices().begin(), tmp.vertices().end());
                    if (b.smoothRadialNormals)
                    {
                        for (usize vi = vOff; vi < allV.size(); ++vi)
                        {
                            const Vec3 rad = (allV[vi].position - b.radialCenter).normalized();
                            allV[vi].normal = (allV[vi].normal * (1.0f - b.radialBlend) + rad * b.radialBlend).normalized();
                        }
                    }
                    for (u32 idx : tmp.indices()) allI.push_back(vOff + idx);

                    subs.push_back(SubMesh{
                        .name = b.name,
                        .indexStart = iSt,
                        .indexCount = static_cast<u32>(tmp.indices().size()),
                        .materialSlot = slot,
                        .defaultMaterialName = b.matName,
                        .bounds = tmp.bounds()
                    });
                }

                mesh->setGeometry(std::move(allV), std::move(allI));
                mesh->clearSubMeshes();
                for (auto& sm : subs) mesh->addSubMesh(std::move(sm));
                mesh->calculateBounds();
                return mesh;
            }

        private:
            std::vector<Bucket> m_buckets;
        };
    }

    // -------------------------------------------------------------------------
    // 1. Classical 16-Flute Ancient Column with Plinth, Moldings & Capital
    // -------------------------------------------------------------------------
    std::unique_ptr<Mesh> WorldMeshFactory::createAncientColumn(f32 height, f32 radius)
    {
        WorldBuilder wb;
        const u32 bStone = wb.bucket("CarvedShaft", "CarvedLimestone");
        const u32 bGold  = wb.bucket("GildedRings", "BrushedGold");

        // Stepped Square Plinth Base
        wb.addOrientedBox(bStone, { 0, 0.14f, 0 }, { radius * 1.48f, 0.14f, radius * 1.48f }, Quat::identity());
        wb.addOrientedBox(bStone, { 0, 0.34f, 0 }, { radius * 1.32f, 0.08f, radius * 1.32f }, Quat::identity());

        // Double-Torus Attic Molding + Tapered 16-Flute Entasis Shaft + Echinus Capital
        const Vec3 T = Vec3::unitY(), R = Vec3::unitX(), F = Vec3::unitZ();
        std::vector<WorldBuilder::Ring> shaft;
        auto addR = [&](f32 y, f32 rad, f32 v, f32 flAmp = 0.0f) {
            shaft.push_back({ { 0, y, 0 }, T, R, F, rad, rad, v, flAmp, flAmp > 0 ? 16u : 0u, 0.0f, { 1,1,1,1 } });
        };

        addR(0.42f, radius * 1.24f, 0.00f);
        addR(0.52f, radius * 1.30f, 0.04f); // lower torus bulge
        addR(0.62f, radius * 1.10f, 0.08f); // scotia cove
        addR(0.72f, radius * 1.18f, 0.12f); // upper torus
        addR(0.80f, radius * 1.00f, 0.15f);

        const f32 shaftBot = 0.82f;
        const f32 shaftTop = height - 0.72f;
        for (int i = 0; i <= 10; ++i)
        {
            const f32 t = static_cast<f32>(i) / 10.0f;
            const f32 y = shaftBot + t * (shaftTop - shaftBot);
            // Classical entasis slight mid-swell + upward taper
            const f32 entasis = 1.0f - t * 0.13f + std::sin(t * kPi) * 0.03f;
            addR(y, radius * entasis, 0.16f + t * 2.4f, 0.095f);
        }

        addR(shaftTop + 0.06f, radius * 0.87f, 2.65f);
        addR(shaftTop + 0.22f, radius * 1.08f, 2.75f); // echinus flare
        addR(shaftTop + 0.40f, radius * 1.30f, 2.85f);
        wb.addLoft(bStone, shaft, 48, true, true, 3.0f);

        // Ornate Gold Necking Ring under Capital
        std::vector<WorldBuilder::Ring> ring = {
            { { 0, shaftTop - 0.04f, 0 }, T, R, F, radius * 0.94f, radius * 0.94f, 0.0f },
            { { 0, shaftTop + 0.03f, 0 }, T, R, F, radius * 0.98f, radius * 0.98f, 0.5f },
            { { 0, shaftTop + 0.09f, 0 }, T, R, F, radius * 0.93f, radius * 0.93f, 1.0f }
        };
        wb.addLoft(bGold, ring, 28, true, true);

        // Square Abacus Crown Block
        wb.addOrientedBox(bStone, { 0, height - 0.16f, 0 }, { radius * 1.42f, 0.16f, radius * 1.42f }, Quat::identity());
        return wb.finalize("AncientColumn");
    }

    // -------------------------------------------------------------------------
    // 2. Curved Stone Voussoir Ruined Archway
    // -------------------------------------------------------------------------
    std::unique_ptr<Mesh> WorldMeshFactory::createRuinedArch(f32 span, f32 height, f32 thickness)
    {
        WorldBuilder wb;
        const u32 bStone = wb.bucket("ArchStone",  "CarvedLimestone");
        const u32 bGold  = wb.bucket("KeystoneTrim", "BrushedGold");

        const f32 halfSpan = span * 0.5f;
        const f32 archRad  = halfSpan - thickness * 0.45f;
        const f32 springY  = (std::max)(1.6f, height - archRad - thickness * 0.6f);

        // Left & Right Stone Piers with Base & Impost Caps
        for (f32 side : { -1.0f, 1.0f })
        {
            const f32 px = side * halfSpan;
            wb.addOrientedBox(bStone, { px, 0.22f, 0 }, { thickness * 0.72f, 0.22f, thickness * 0.78f }, Quat::identity());
            wb.addOrientedBox(bStone, { px, springY * 0.5f + 0.1f, 0 }, { thickness * 0.54f, springY * 0.5f - 0.1f, thickness * 0.58f }, Quat::identity());
            wb.addOrientedBox(bStone, { px, springY + 0.14f, 0 }, { thickness * 0.68f, 0.14f, thickness * 0.74f }, Quat::identity());
        }

        // 13 Articulated Voussoir Arch Stones + Elevated Sculpted Keystone
        const int numBlocks = 13;
        for (int i = 0; i < numBlocks; ++i)
        {
            const f32 t = (static_cast<f32>(i) + 0.5f) / static_cast<f32>(numBlocks);
            const f32 angle = kPi * (1.0f - t); // pi (left) -> 0 (right)
            const bool isKeystone = (i == numBlocks / 2);
            const f32 rMid = halfSpan;
            const Vec3 pos{
                std::cos(angle) * rMid,
                springY + 0.18f + std::sin(angle) * (archRad + thickness * 0.45f),
                0.0f
            };
            const Quat rot = Quat::fromAxisAngle(Vec3::unitZ(), angle - kHalfPi);
            const f32 blockW = (kPi * rMid / static_cast<f32>(numBlocks)) * 0.53f;
            const f32 blockH = isKeystone ? (thickness * 0.68f) : (thickness * 0.50f);
            const f32 blockD = isKeystone ? (thickness * 0.66f) : (thickness * 0.56f);
            wb.addOrientedBox(bStone, pos, { blockW, blockH, blockD }, rot);
            if (isKeystone)
            {
                wb.addOrientedBox(bGold, pos + Vec3{ 0, 0, blockD * 0.85f }, { blockW * 0.45f, blockH * 0.55f, 0.08f }, rot);
                wb.addOrientedBox(bGold, pos - Vec3{ 0, 0, blockD * 0.85f }, { blockW * 0.45f, blockH * 0.55f, 0.08f }, rot);
            }
        }
        return wb.finalize("RuinedArch");
    }

    // -------------------------------------------------------------------------
    // 3. Carved Basalt Runic Obelisk with Glowing Arcane Channels & Floating Cap
    // -------------------------------------------------------------------------
    std::unique_ptr<Mesh> WorldMeshFactory::createRunicObelisk(f32 height)
    {
        WorldBuilder wb;
        const u32 bStone = wb.bucket("BasaltMonolith", "ObsidianBasalt");
        const u32 bGlow  = wb.bucket("ArcaneRunes",    "AetherCyanGlow");
        const u32 bGold  = wb.bucket("RuneBindings",   "BrushedGold");

        const Vec3 T = Vec3::unitY(), R = Vec3::unitX(), F = Vec3::unitZ();
        // Stepped Pedestal + Octagonal Beveled Tapered Shaft
        std::vector<WorldBuilder::Ring> body = {
            { { 0, 0.00f, 0 }, T, R, F, 0.92f, 0.92f, 0.0f, 0, 0, 0.82f },
            { { 0, 0.42f, 0 }, T, R, F, 0.86f, 0.86f, 0.1f, 0, 0, 0.82f },
            { { 0, 0.65f, 0 }, T, R, F, 0.62f, 0.62f, 0.2f, 0, 0, 0.78f },
            { { 0, height * 0.76f, 0 }, T, R, F, 0.38f, 0.38f, 1.8f, 0, 0, 0.78f },
            { { 0, height * 0.80f, 0 }, T, R, F, 0.24f, 0.24f, 2.0f, 0, 0, 0.70f }
        };
        wb.addLoft(bStone, body, 8, true, true);

        // Glowing Recessed Energy Conduit Strips on all 4 Cardinal Faces
        for (int s = 0; s < 4; ++s)
        {
            const f32 ang = static_cast<f32>(s) * kHalfPi;
            const Vec3 dir{ std::sin(ang), 0.0f, std::cos(ang) };
            const Quat rot = Quat::fromAxisAngle(Vec3::unitY(), ang);
            wb.addOrientedBox(bGlow, dir * 0.48f + Vec3{ 0, height * 0.42f, 0 }, { 0.055f, height * 0.30f, 0.045f }, rot);
        }

        // Gold Collar Band
        std::vector<WorldBuilder::Ring> band = {
            { { 0, height * 0.70f, 0 }, T, R, F, 0.46f, 0.46f, 0.0f, 0, 0, 0.78f },
            { { 0, height * 0.75f, 0 }, T, R, F, 0.44f, 0.44f, 1.0f, 0, 0, 0.78f }
        };
        wb.addLoft(bGold, band, 8, true, true);

        // Suspended Glowing Floating Pyramidion Crown
        std::vector<WorldBuilder::Ring> cap = {
            { { 0, height * 0.84f, 0 }, T, R, F, 0.02f, 0.02f, 0.0f },
            { { 0, height * 0.90f, 0 }, T, R, F, 0.30f, 0.30f, 0.4f, 0, 0, 0.85f },
            { { 0, height * 1.04f, 0 }, T, R, F, 0.01f, 0.01f, 1.0f }
        };
        wb.addLoft(bGlow, cap, 4, true, true);
        return wb.finalize("RunicObelisk");
    }

    // -------------------------------------------------------------------------
    // 4. Organic Multi-Branch Oak Tree with Wind-Weighted Layered Foliage
    // -------------------------------------------------------------------------
    std::unique_ptr<Mesh> WorldMeshFactory::createOakTree(u32 seed)
    {
        WorldBuilder wb;
        const u32 bBark = wb.bucket("GnarledBark", "TreeBark");
        const u32 bLeaf = wb.bucket("OakCanopy",   "LushFoliage");

        const Vec3 T = Vec3::unitY(), R = Vec3::unitX(), F = Vec3::unitZ();
        // Flared Root Buttresses + Curved Organic Trunk
        std::vector<WorldBuilder::Ring> trunk;
        for (int i = 0; i <= 8; ++i)
        {
            const f32 t = static_cast<f32>(i) / 8.0f;
            const f32 y = t * 3.6f;
            const f32 rad = (i == 0) ? 0.56f : (0.40f * (1.0f - t * 0.52f) + (i == 1 ? 0.06f : 0.0f));
            const f32 leanX = std::sin(t * 2.2f + static_cast<f32>(seed)) * 0.18f * t;
            const f32 leanZ = std::cos(t * 1.9f + static_cast<f32>(seed)) * 0.14f * t;
            const f32 fl = (i <= 2) ? 0.18f * (1.0f - t * 3.0f) : 0.04f;
            trunk.push_back({ { leanX, y, leanZ }, T, R, F, rad, rad, t * 2.5f, (std::max)(0.0f, fl), 5u, 0.0f, { 1, 1, 1, t * 0.15f } });
        }
        wb.addLoft(bBark, trunk, 12, true, true);

        const Vec3 crownBase = trunk.back().center;

        // 5 Curved Primary Branches + Organic Bumpy Foliage Canopy Clusters (vertex alpha = wind weight!)
        const int numBranches = 5;
        for (int br = 0; br < numBranches; ++br)
        {
            const f32 az = (static_cast<f32>(br) / static_cast<f32>(numBranches)) * kTwoPi + static_cast<f32>(seed % 17) * 0.25f;
            const Vec3 dir{ std::cos(az) * 0.72f, 0.68f + (br % 2) * 0.12f, std::sin(az) * 0.72f };
            const Vec3 bT = dir.normalized();
            const Vec3 bR = Vec3::cross(bT, Vec3::unitY()).normalized();
            const Vec3 bF = Vec3::cross(bR, bT).normalized();

            std::vector<WorldBuilder::Ring> branch;
            Vec3 tipPos = crownBase;
            for (int k = 0; k <= 4; ++k)
            {
                const f32 u = static_cast<f32>(k) / 4.0f;
                tipPos = crownBase + Vec3{ 0, -0.35f + (br % 2) * 0.22f, 0 } + bT * (u * 2.25f) + Vec3{ 0, std::sin(u * kPi) * 0.28f, 0 };
                const f32 r = 0.17f * (1.0f - u * 0.68f);
                branch.push_back({ tipPos, bT, bR, bF, r, r, u * 1.5f, 0, 0, 0, { 1, 1, 1, 0.15f + u * 0.25f } });
            }
            wb.addLoft(bBark, branch, 8, true, true);

            // Organic multi-tuft foliage canopy clusters (overlapping natural leaf masses — zero single-ball look!)
            const Vec3 tipBase = tipPos + Vec3{ 0, 0.25f, 0 };
            wb.addDisplacedSphere(
                bLeaf, tipBase,
                { 1.15f, 0.82f, 1.08f },
                12, 8, 3.1f, 0.34f, seed + static_cast<u32>(br * 53),
                { 0.14f, 0.34f, 0.11f, 0.45f },
                { 0.38f, 0.64f, 0.20f, 1.00f });
            wb.addDisplacedSphere(
                bLeaf, tipBase + Vec3{ std::cos(az + 0.6f) * 0.72f, 0.38f, std::sin(az + 0.6f) * 0.72f },
                { 0.88f, 0.68f, 0.84f },
                10, 7, 3.4f, 0.36f, seed + static_cast<u32>(br * 97 + 13),
                { 0.16f, 0.38f, 0.12f, 0.55f },
                { 0.44f, 0.72f, 0.22f, 1.00f });
        }

        // Layered Asymmetric Crown Foliage Peaks
        wb.addDisplacedSphere(
            bLeaf, crownBase + Vec3{ -0.45f, 1.95f, 0.30f },
            { 1.45f, 1.05f, 1.38f },
            14, 10, 3.0f, 0.34f, seed + 901,
            { 0.16f, 0.38f, 0.13f, 0.55f },
            { 0.48f, 0.74f, 0.24f, 1.00f });
        wb.addDisplacedSphere(
            bLeaf, crownBase + Vec3{ 0.52f, 2.25f, -0.25f },
            { 1.32f, 0.96f, 1.25f },
            14, 10, 3.2f, 0.34f, seed + 977,
            { 0.18f, 0.42f, 0.14f, 0.60f },
            { 0.52f, 0.78f, 0.26f, 1.00f });

        return wb.finalize("OakTree");
    }

    // -------------------------------------------------------------------------
    // 5. Alpine Pine / Conifer Tree with Tiered Drooping Bough Whorls
    // -------------------------------------------------------------------------
    std::unique_ptr<Mesh> WorldMeshFactory::createPineTree(u32 seed)
    {
        WorldBuilder wb;
        const u32 bBark = wb.bucket("PineBark",    "TreeBark");
        const u32 bLeaf = wb.bucket("PineNeedles", "PineNeedles");

        const Vec3 T = Vec3::unitY(), R = Vec3::unitX(), F = Vec3::unitZ();
        std::vector<WorldBuilder::Ring> trunk = {
            { { 0, 0.0f, 0 }, T, R, F, 0.36f, 0.36f, 0.0f, 0.1f, 5u, 0, { 1,1,1,0.0f } },
            { { 0, 1.6f, 0 }, T, R, F, 0.24f, 0.24f, 1.0f, 0.0f, 0u, 0, { 1,1,1,0.08f } },
            { { 0, 6.2f, 0 }, T, R, F, 0.06f, 0.06f, 3.0f, 0.0f, 0u, 0, { 1,1,1,0.25f } }
        };
        wb.addLoft(bBark, trunk, 10, true, true);

        // 6 Star-Fluted Tiered Conifer Bough Skirts
        const int tiers = 6;
        for (int t = 0; t < tiers; ++t)
        {
            const f32 f = static_cast<f32>(t) / static_cast<f32>(tiers - 1);
            const f32 baseY = 1.45f + f * 4.55f;
            const f32 rad   = 2.10f * (1.0f - f * 0.72f);
            const f32 h     = 1.55f * (1.0f - f * 0.38f);
            const f32 windW = 0.35f + f * 0.65f;
            const Vec4 colBot{ 0.10f, 0.26f, 0.14f, windW };
            const Vec4 colTop{ 0.22f, 0.48f, 0.24f, windW };
            const u32 boughs = 7u + static_cast<u32>((seed + t) % 3);

            std::vector<WorldBuilder::Ring> skirt = {
                { { 0, baseY - 0.18f, 0 }, T, R, F, rad * 1.05f, rad * 1.05f, 0.0f, 0.34f, boughs, 0.0f, colBot },
                { { 0, baseY + h * 0.35f, 0 }, T, R, F, rad * 0.68f, rad * 0.68f, 0.5f, 0.26f, boughs, 0.0f, colBot },
                { { 0, baseY + h, 0 }, T, R, F, 0.04f, 0.04f, 1.0f, 0.0f, 0u, 0.0f, colTop }
            };
            wb.addLoft(bLeaf, skirt, 24, true, true);
        }
        return wb.finalize("PineTree");
    }

    // -------------------------------------------------------------------------
    // 6. Sculpted Geodesic Ridged Boulder
    // -------------------------------------------------------------------------
    std::unique_ptr<Mesh> WorldMeshFactory::createSculptedBoulder(f32 radius, u32 seed)
    {
        WorldBuilder wb;
        const u32 bRock = wb.bucket("AlpineBoulder", "AlpineRock");
        wb.addDisplacedSphere(
            bRock,
            { 0.0f, radius * 0.45f, 0.0f },
            { radius * 1.15f, radius * 0.78f, radius * 0.98f },
            20, 14, 2.2f, 0.34f, seed,
            { 0.48f, 0.49f, 0.52f, 1.0f },
            { 0.72f, 0.76f, 0.70f, 1.0f },
            true);
        return wb.finalize("SculptedBoulder");
    }

    // -------------------------------------------------------------------------
    // 7. Forged Iron Sanctuary Brazier Stand with Glowing Ember Bowl
    // -------------------------------------------------------------------------
    std::unique_ptr<Mesh> WorldMeshFactory::createBrazierStand()
    {
        WorldBuilder wb;
        const u32 bIron  = wb.bucket("ForgedTripod", "ForgedIron");
        const u32 bGold  = wb.bucket("RimFiligree",  "BrushedGold");
        const u32 bEmber = wb.bucket("GlowingCoals", "MoltenEmber");

        const Vec3 T = Vec3::unitY(), R = Vec3::unitX(), F = Vec3::unitZ();
        // Curved Tripod Legs
        for (int i = 0; i < 3; ++i)
        {
            const f32 ang = static_cast<f32>(i) * (kTwoPi / 3.0f);
            const Vec3 dir{ std::cos(ang), 0.0f, std::sin(ang) };
            std::vector<WorldBuilder::Ring> leg;
            for (int k = 0; k <= 5; ++k)
            {
                const f32 u = static_cast<f32>(k) / 5.0f;
                const f32 radOut = 0.56f * (1.0f - u * 0.48f) + std::sin(u * kPi) * 0.08f;
                const Vec3 p = dir * radOut + Vec3{ 0, u * 1.18f, 0 };
                leg.push_back({ p, T, R, F, 0.065f * (1.0f - u * 0.25f), 0.065f * (1.0f - u * 0.25f), u });
            }
            wb.addLoft(bIron, leg, 8, true, true);
        }

        // Fluted Cast-Iron Fire Basin
        std::vector<WorldBuilder::Ring> bowl = {
            { { 0, 0.92f, 0 }, T, R, F, 0.14f, 0.14f, 0.0f },
            { { 0, 1.04f, 0 }, T, R, F, 0.44f, 0.44f, 0.3f, 0.08f, 12u },
            { { 0, 1.24f, 0 }, T, R, F, 0.64f, 0.64f, 0.7f, 0.06f, 12u },
            { { 0, 1.32f, 0 }, T, R, F, 0.70f, 0.70f, 1.0f }
        };
        wb.addLoft(bIron, bowl, 24, true, true);

        // Gold Rim Ring
        std::vector<WorldBuilder::Ring> rim = {
            { { 0, 1.28f, 0 }, T, R, F, 0.72f, 0.72f, 0.0f },
            { { 0, 1.35f, 0 }, T, R, F, 0.73f, 0.73f, 1.0f }
        };
        wb.addLoft(bGold, rim, 24, true, true);

        // Glowing Coals Mound inside Basin
        wb.addDisplacedSphere(
            bEmber, { 0, 1.26f, 0 }, { 0.54f, 0.18f, 0.54f },
            14, 8, 3.2f, 0.28f, 512,
            { 1.0f, 0.28f, 0.05f, 1.0f },
            { 1.0f, 0.85f, 0.30f, 1.0f }, true);

        return wb.finalize("BrazierStand");
    }

    // -------------------------------------------------------------------------
    // 8. Faceted Hexagonal Aether Crystal Cluster
    // -------------------------------------------------------------------------
    std::unique_ptr<Mesh> WorldMeshFactory::createAetherCrystalCluster(u32 seed)
    {
        WorldBuilder wb;
        const u32 bRock = wb.bucket("CrystalSocket", "ObsidianBasalt");
        const u32 bCrys = wb.bucket("AetherSpire",   "AetherCyanGlow");

        wb.addDisplacedSphere(bRock, { 0, 0.22f, 0 }, { 0.72f, 0.34f, 0.68f }, 12, 8, 2.5f, 0.3f, seed, { 0.4f,0.42f,0.48f,1 }, { 0.6f,0.65f,0.72f,1 }, true);

        struct SpireSpec { Vec3 dir; Vec3 offset; f32 height; f32 rad; };
        const std::array<SpireSpec, 5> spires = {{
            { {  0.04f, 1.00f, -0.03f }, {  0.00f, 0.18f,  0.00f }, 2.15f, 0.24f },
            { {  0.42f, 0.88f,  0.22f }, {  0.22f, 0.15f,  0.12f }, 1.48f, 0.17f },
            { { -0.38f, 0.90f,  0.26f }, { -0.24f, 0.14f,  0.14f }, 1.35f, 0.16f },
            { { -0.18f, 0.86f, -0.46f }, { -0.10f, 0.14f, -0.22f }, 1.25f, 0.15f },
            { {  0.34f, 0.82f, -0.44f }, {  0.18f, 0.12f, -0.20f }, 1.05f, 0.13f }
        }};

        for (const auto& s : spires)
        {
            const Vec3 T = s.dir.normalized();
            Vec3 ref = (std::abs(T.x) < 0.9f) ? Vec3::unitX() : Vec3::unitZ();
            const Vec3 F = Vec3::cross(ref, T).normalized();
            const Vec3 R = Vec3::cross(T, F).normalized();
            std::vector<WorldBuilder::Ring> shard = {
                { s.offset, T, R, F, s.rad * 0.92f, s.rad * 0.92f, 0.0f },
                { s.offset + T * (s.height * 0.72f), T, R, F, s.rad * 1.06f, s.rad * 1.06f, 0.7f },
                { s.offset + T * s.height, T, R, F, 0.005f, 0.005f, 1.0f }
            };
            wb.addLoft(bCrys, shard, 6, true, true);
        }
        return wb.finalize("AetherCrystalCluster");
    }

    // -------------------------------------------------------------------------
    // 9. Ornate Gyroscopic Relic Artifact (Collectible / Altar Focus)
    // -------------------------------------------------------------------------
    std::unique_ptr<Mesh> WorldMeshFactory::createRelicArtifact()
    {
        WorldBuilder wb;
        const u32 bGold = wb.bucket("AstrolabeRings", "BrushedGold");
        const u32 bGem  = wb.bucket("RelicCore",      "AetherCyanGlow");

        // Twin interlocking sculpted golden rings
        auto addTorusRing = [&](f32 majorR, f32 minorR, const Quat& rot) {
            const u32 segs = 28;
            std::vector<WorldBuilder::Ring> ringPts;
            for (u32 i = 0; i <= segs; ++i)
            {
                const f32 u = static_cast<f32>(i) / static_cast<f32>(segs);
                const f32 a = u * kTwoPi;
                const Vec3 pos = rot.rotate({ std::cos(a) * majorR, std::sin(a) * majorR, 0.0f });
                const Vec3 T = rot.rotate({ -std::sin(a), std::cos(a), 0.0f }).normalized();
                const Vec3 F = rot.rotate(Vec3::unitZ()).normalized();
                const Vec3 R = Vec3::cross(T, F).normalized();
                ringPts.push_back({ pos, T, R, F, minorR, minorR * 1.35f, u * 4.0f, 0, 0, 0.45f });
            }
            wb.addLoft(bGold, ringPts, 10, false, false);
        };
        addTorusRing(0.56f, 0.048f, Quat::identity());
        addTorusRing(0.42f, 0.038f, Quat::fromEulerDeg({ 55.0f, 35.0f, 0.0f }));

        // Faceted glowing octahedral Aether Gem at center
        const Vec3 T = Vec3::unitY(), R = Vec3::unitX(), F = Vec3::unitZ();
        std::vector<WorldBuilder::Ring> gem = {
            { { 0, -0.32f, 0 }, T, R, F, 0.005f, 0.005f, 0.0f },
            { { 0,  0.00f, 0 }, T, R, F, 0.22f,  0.22f,  0.5f },
            { { 0,  0.32f, 0 }, T, R, F, 0.005f, 0.005f, 1.0f }
        };
        wb.addLoft(bGem, gem, 6, true, true);
        return wb.finalize("RelicArtifact");
    }

    // -------------------------------------------------------------------------
    // 10. High-Res Subdivided Water Plane (for GPU Gerstner Wave Displacement)
    // -------------------------------------------------------------------------
    std::unique_ptr<Mesh> WorldMeshFactory::createWaterSurface(f32 width, f32 depth, u32 resolution)
    {
        auto mesh = std::make_unique<Mesh>("WaterSurface");
        const u32 n = std::clamp(resolution, 16u, 140u);
        std::vector<Vertex> verts;
        std::vector<u32> indices;
        verts.reserve(static_cast<usize>(n + 1) * (n + 1));
        indices.reserve(static_cast<usize>(n) * n * 6);

        for (u32 z = 0; z <= n; ++z)
        {
            const f32 vz = static_cast<f32>(z) / static_cast<f32>(n);
            for (u32 x = 0; x <= n; ++x)
            {
                const f32 vx = static_cast<f32>(x) / static_cast<f32>(n);
                Vertex v{};
                v.position = { (vx - 0.5f) * width, 0.0f, (vz - 0.5f) * depth };
                v.normal   = Vec3::unitY();
                v.tangent  = { 1.0f, 0.0f, 0.0f, 1.0f };
                v.texCoord = { vx * 12.0f, vz * 12.0f };
                v.color    = { 1.0f, 1.0f, 1.0f, 1.0f };
                verts.push_back(v);
            }
        }
        const u32 stride = n + 1;
        for (u32 z = 0; z < n; ++z)
        {
            for (u32 x = 0; x < n; ++x)
            {
                const u32 i00 = z * stride + x;
                const u32 i10 = (z + 1) * stride + x;
                const u32 i11 = i10 + 1;
                const u32 i01 = i00 + 1;
                // Upward +Y normal in LH CW: (i00, i10, i11) -> e1=(0,0,+dz), e2=(+dx,0,+dz) -> cross = (+dz*0, +dx*dz, 0) = +Y!
                indices.push_back(i00); indices.push_back(i10); indices.push_back(i11);
                indices.push_back(i00); indices.push_back(i11); indices.push_back(i01);
            }
        }
        mesh->setGeometry(std::move(verts), std::move(indices));
        mesh->clearSubMeshes();
        mesh->addSubMesh(SubMesh{ "WaterSurface", 0, mesh->indexCount(), 0, "AlpineWater", mesh->bounds() });
        return mesh;
    }

    // -------------------------------------------------------------------------
    // 11. Wind-Animated Curved Wild Grass Tuft
    // -------------------------------------------------------------------------
    std::unique_ptr<Mesh> WorldMeshFactory::createGrassTuft()
    {
        WorldBuilder wb;
        const u32 bGrass = wb.bucket("GrassBlades", "LushFoliage");

        // 7 curved tapering blades fanning outward (vertex alpha = 0 at root -> 1 at tip for GPU wind!)
        for (int i = 0; i < 7; ++i)
        {
            const f32 ang = static_cast<f32>(i) * (kTwoPi / 7.0f) + 0.3f;
            const f32 lean = 0.25f + (i % 3) * 0.14f;
            const f32 h = 0.55f + (i % 3) * 0.16f;
            const Vec3 outDir{ std::cos(ang), 0.0f, std::sin(ang) };
            const Vec3 T = (Vec3::unitY() + outDir * lean).normalized();
            const Vec3 R = Vec3{ -std::sin(ang), 0.0f, std::cos(ang) };
            const Vec3 F = Vec3::cross(R, T).normalized();
            std::vector<WorldBuilder::Ring> blade = {
                { outDir * 0.08f, T, R, F, 0.048f, 0.012f, 0.0f, 0, 0, 0, { 0.22f, 0.42f, 0.14f, 0.0f } },
                { outDir * 0.14f + Vec3{ 0, h * 0.55f, 0 }, T, R, F, 0.036f, 0.010f, 0.55f, 0, 0, 0, { 0.34f, 0.60f, 0.18f, 0.55f } },
                { outDir * (0.20f + lean * 0.45f) + Vec3{ 0, h, 0 }, T, R, F, 0.006f, 0.004f, 1.0f, 0, 0, 0, { 0.56f, 0.80f, 0.28f, 1.0f } }
            };
            wb.addLoft(bGrass, blade, 4, false, true);
        }
        return wb.finalize("GrassTuft");
    }

    // -------------------------------------------------------------------------
    // 12. Sculpted Flowering Blossom Tree (Curved Trunk + Soft Spherical-Normal Canopy Clouds)
    // -------------------------------------------------------------------------
    std::unique_ptr<Mesh> WorldMeshFactory::createBlossomTree(u32 seed)
    {
        WorldBuilder wb;
        const u32 bBark    = wb.bucket("BlossomBark",   "StylizedWarmBark");
        const u32 bCanopy  = wb.bucket("BlossomCanopy", "SakuraBlossomFoliage");
        // Smooth radial normals from canopy core make sunlight wrap softly like painted blossom clouds!
        wb.setBucketRadialNormals(bCanopy, { 0.25f, 4.9f, 0.10f }, 0.72f);

        auto addOrganicLimb = [&](const Vec3& start, const Vec3& mid, const Vec3& end, f32 r0, f32 r1, u32 steps, u32 segs) {
            std::vector<WorldBuilder::Ring> rings;
            for (u32 i = 0; i <= steps; ++i)
            {
                const f32 t = static_cast<f32>(i) / static_cast<f32>(steps);
                const f32 omt = 1.0f - t;
                const Vec3 pos = start * (omt * omt) + mid * (2.0f * omt * t) + end * (t * t);
                const Vec3 tan = ((mid - start) * (2.0f * omt) + (end - mid) * (2.0f * t)).normalized();
                const Vec3 upRef = (std::abs(tan.y) < 0.96f) ? Vec3::unitY() : Vec3::unitX();
                const Vec3 R = Vec3::cross(upRef, tan).normalized();
                const Vec3 F = Vec3::cross(tan, R).normalized();
                const f32 flare = (i == 0) ? 1.48f : (i == 1 ? 1.15f : 1.0f);
                const f32 rad = (r0 + (r1 - r0) * t) * flare;
                const f32 shade = 0.78f + 0.22f * t;
                rings.push_back({ pos, tan, R, F, rad, rad * 0.94f, t * 2.8f, 0.05f, 5u, 0.0f, { shade, shade * 0.95f, shade * 0.90f, 0.0f } });
            }
            wb.addLoft(bBark, rings, segs, true, true, 1.8f);
        };

        // Graceful S-curved gnarled mountain trunk
        addOrganicLimb({ 0.0f, -0.15f, 0.0f }, { -0.22f, 1.55f, 0.14f }, { 0.20f, 3.10f, -0.05f }, 0.44f, 0.24f, 9, 14);

        // Exposed surface roots gripping hillside
        for (int r = 0; r < 4; ++r)
        {
            const f32 a = static_cast<f32>(r) * (kTwoPi * 0.25f) + 0.45f;
            addOrganicLimb(
                { std::cos(a) * 0.22f, 0.35f, std::sin(a) * 0.22f },
                { std::cos(a) * 0.65f, 0.08f, std::sin(a) * 0.65f },
                { std::cos(a) * 1.15f, -0.28f, std::sin(a) * 1.15f },
                0.18f, 0.05f, 4, 8);
        }

        // 5 sweeping main boughs fanning asymmetrically into a lush mountain sakura crown
        struct BoughDef { Vec3 start; Vec3 mid; Vec3 tip; f32 r0; f32 r1; };
        const std::array<BoughDef, 5> boughs = {{
            { { 0.14f, 2.75f, -0.02f }, { -1.15f, 3.65f,  0.42f }, { -2.45f, 4.65f,  0.85f }, 0.21f, 0.07f },
            { { 0.18f, 2.95f, -0.04f }, {  1.25f, 3.85f, -0.35f }, {  2.55f, 4.95f, -0.60f }, 0.20f, 0.07f },
            { { 0.16f, 2.85f, -0.03f }, { -0.35f, 4.10f, -1.10f }, { -0.95f, 5.45f, -1.95f }, 0.19f, 0.06f },
            { { 0.20f, 3.05f,  0.00f }, {  0.75f, 4.20f,  1.05f }, {  1.55f, 5.15f,  1.85f }, 0.18f, 0.06f },
            { { 0.18f, 3.00f, -0.04f }, {  0.10f, 4.45f,  0.12f }, {  0.25f, 5.85f,  0.15f }, 0.20f, 0.07f }
        }};
        for (const auto& b : boughs)
        {
            addOrganicLimb(b.start, b.mid, b.tip, b.r0, b.r1, 6, 10);
        }

        // 32 sculpted airy sakura blossom sprig clusters with sunlit blush-white crowns & deeper rose undersides
        struct PuffDef { Vec3 center; Vec3 radii; };
        const std::array<PuffDef, 32> puffs = {{
            { { -2.65f, 4.75f,  0.85f }, { 0.92f, 0.62f, 0.86f } },
            { { -2.10f, 5.20f,  0.40f }, { 0.98f, 0.68f, 0.90f } },
            { { -3.15f, 4.45f,  0.15f }, { 0.78f, 0.52f, 0.74f } },
            { { -1.55f, 4.65f,  1.25f }, { 0.85f, 0.56f, 0.80f } },
            { { -1.40f, 5.60f,  0.80f }, { 0.90f, 0.64f, 0.84f } },
            { { -2.55f, 5.35f, -0.45f }, { 0.82f, 0.56f, 0.78f } },
            { {  2.55f, 5.00f, -0.55f }, { 0.95f, 0.64f, 0.88f } },
            { {  1.85f, 5.45f, -0.20f }, { 1.00f, 0.70f, 0.92f } },
            { {  3.10f, 4.65f,  0.15f }, { 0.78f, 0.52f, 0.72f } },
            { {  1.95f, 4.65f, -1.25f }, { 0.84f, 0.58f, 0.78f } },
            { {  2.45f, 5.55f,  0.45f }, { 0.86f, 0.58f, 0.80f } },
            { {  1.35f, 5.90f, -0.75f }, { 0.88f, 0.62f, 0.82f } },
            { { -0.95f, 5.65f, -1.75f }, { 0.92f, 0.64f, 0.86f } },
            { { -0.15f, 6.05f, -1.15f }, { 0.96f, 0.68f, 0.88f } },
            { {  0.85f, 5.55f, -1.55f }, { 0.86f, 0.60f, 0.80f } },
            { {  1.55f, 5.20f,  1.65f }, { 0.90f, 0.62f, 0.84f } },
            { {  0.55f, 5.35f,  1.50f }, { 0.88f, 0.62f, 0.82f } },
            { { -0.55f, 5.10f,  1.45f }, { 0.84f, 0.58f, 0.78f } },
            { {  0.20f, 6.25f,  0.15f }, { 1.15f, 0.78f, 1.08f } },
            { { -0.75f, 6.15f,  0.30f }, { 0.92f, 0.66f, 0.86f } },
            { {  1.05f, 6.05f,  0.40f }, { 0.90f, 0.64f, 0.84f } },
            { {  0.15f, 6.80f, -0.15f }, { 0.92f, 0.62f, 0.86f } },
            { { -1.95f, 5.00f, -0.95f }, { 0.84f, 0.58f, 0.80f } },
            { {  2.20f, 5.10f,  0.85f }, { 0.84f, 0.56f, 0.78f } },
            { { -0.35f, 4.85f,  0.60f }, { 0.74f, 0.50f, 0.70f } },
            { {  0.65f, 4.95f,  0.55f }, { 0.76f, 0.52f, 0.72f } },
            { { -1.15f, 6.45f, -0.35f }, { 0.80f, 0.56f, 0.76f } },
            { {  0.95f, 6.50f, -0.45f }, { 0.82f, 0.56f, 0.76f } },
            { { -2.85f, 5.05f,  1.15f }, { 0.68f, 0.46f, 0.64f } },
            { {  2.85f, 5.20f, -0.95f }, { 0.70f, 0.46f, 0.66f } },
            { {  0.15f, 5.75f,  1.25f }, { 0.76f, 0.54f, 0.72f } },
            { { -0.25f, 6.65f,  0.65f }, { 0.74f, 0.50f, 0.70f } }
        }};

        const Vec4 colBottom{ 0.72f, 0.34f, 0.52f, 0.35f }; // Rich magenta-rose shaded sprig base
        const Vec4 colTop   { 1.00f, 0.90f, 0.95f, 0.95f }; // Luminous sunlit cream-pink blossom tips
        for (u32 i = 0; i < static_cast<u32>(puffs.size()); ++i)
        {
            wb.addDisplacedSphere(
                bCanopy, puffs[i].center, puffs[i].radii,
                12, 9, 3.8f, 0.32f, seed + i * 29u, colBottom, colTop, false);
        }

        return wb.finalize("BlossomTree");
    }

    // -------------------------------------------------------------------------
    // 13. Sculpted Flowering Mountain Shrub (Lush Emerald Leaf Clusters + Delicate Golden Wildflowers)
    // -------------------------------------------------------------------------
    std::unique_ptr<Mesh> WorldMeshFactory::createFloweringShrub(u32 seed)
    {
        WorldBuilder wb;
        const u32 bLeaves  = wb.bucket("ShrubLeaves",  "StylizedEmeraldShrub");
        const u32 bFlowers = wb.bucket("ShrubFlowers", "GoldenShrubFoliage");
        wb.setBucketRadialNormals(bLeaves,  { 0.0f, 0.42f, 0.0f }, 0.65f);
        wb.setBucketRadialNormals(bFlowers, { 0.0f, 0.68f, 0.0f }, 0.72f);

        struct Lobe { Vec3 c; Vec3 r; };
        const std::array<Lobe, 10> leaves = {{
            { {  0.00f, 0.44f,  0.00f }, { 0.56f, 0.42f, 0.54f } },
            { { -0.46f, 0.34f,  0.18f }, { 0.40f, 0.32f, 0.38f } },
            { {  0.46f, 0.36f, -0.14f }, { 0.42f, 0.34f, 0.40f } },
            { {  0.12f, 0.32f,  0.44f }, { 0.38f, 0.30f, 0.36f } },
            { { -0.18f, 0.34f, -0.42f }, { 0.40f, 0.32f, 0.38f } },
            { { -0.22f, 0.62f,  0.12f }, { 0.34f, 0.28f, 0.32f } },
            { {  0.24f, 0.60f, -0.10f }, { 0.32f, 0.26f, 0.30f } },
            { {  0.34f, 0.42f,  0.32f }, { 0.30f, 0.26f, 0.30f } },
            { { -0.34f, 0.40f, -0.28f }, { 0.32f, 0.26f, 0.30f } },
            { {  0.02f, 0.74f,  0.02f }, { 0.28f, 0.24f, 0.28f } }
        }};

        // Deep forest emerald base -> vibrant sunlit grass-green upper tufts
        const Vec4 leafBase{ 0.35f, 0.58f, 0.28f, 0.12f };
        const Vec4 leafTip { 0.78f, 1.00f, 0.42f, 0.85f };
        for (u32 i = 0; i < static_cast<u32>(leaves.size()); ++i)
        {
            wb.addDisplacedSphere(
                bLeaves, leaves[i].c, leaves[i].r,
                10, 8, 4.2f, 0.34f, seed + i * 31u, leafBase, leafTip, false);
        }

        // Delicate small golden wildflower clusters perched across the crown of the emerald bush!
        const std::array<Lobe, 9> flowers = {{
            { { -0.26f, 0.84f,  0.16f }, { 0.15f, 0.13f, 0.15f } },
            { {  0.22f, 0.82f, -0.14f }, { 0.14f, 0.12f, 0.14f } },
            { {  0.02f, 0.94f,  0.04f }, { 0.16f, 0.13f, 0.16f } },
            { { -0.52f, 0.58f,  0.24f }, { 0.13f, 0.11f, 0.13f } },
            { {  0.50f, 0.62f, -0.16f }, { 0.13f, 0.11f, 0.13f } },
            { {  0.18f, 0.60f,  0.46f }, { 0.12f, 0.10f, 0.12f } },
            { { -0.20f, 0.62f, -0.44f }, { 0.12f, 0.10f, 0.12f } },
            { {  0.38f, 0.68f,  0.28f }, { 0.12f, 0.10f, 0.12f } },
            { { -0.36f, 0.66f, -0.24f }, { 0.12f, 0.10f, 0.12f } }
        }};
        const Vec4 flwBase{ 0.90f, 0.72f, 0.14f, 0.45f };
        const Vec4 flwTip { 1.00f, 0.98f, 0.45f, 0.95f };
        for (u32 i = 0; i < static_cast<u32>(flowers.size()); ++i)
        {
            wb.addDisplacedSphere(
                bFlowers, flowers[i].c, flowers[i].r,
                8, 6, 3.6f, 0.28f, seed + 500u + i * 19u, flwBase, flwTip, false);
        }

        return wb.finalize("FloweringShrub");
    }

    // -------------------------------------------------------------------------
    // 14. Traditional Shrine Pathway Lantern Post (Vermilion Wood + Glowing Paper Lamp)
    // -------------------------------------------------------------------------
    std::unique_ptr<Mesh> WorldMeshFactory::createStoneLantern()
    {
        WorldBuilder wb;
        const u32 bBase = wb.bucket("LanternBase", "MossyStoneSteps");
        const u32 bWood = wb.bucket("LanternWood", "VermilionLanternWood");
        const u32 bLamp = wb.bucket("LanternGlow", "EmissiveAmber");

        // Mossy stepped stone footing
        wb.addOrientedBox(bBase, { 0.0f, 0.10f, 0.0f }, { 0.36f, 0.10f, 0.36f }, Quat::identity());
        wb.addOrientedBox(bBase, { 0.0f, 0.25f, 0.0f }, { 0.26f, 0.06f, 0.26f }, Quat::identity());

        // Vermilion central wooden post + cross-brace brackets
        wb.addOrientedBox(bWood, { 0.0f, 0.98f, 0.0f }, { 0.095f, 0.72f, 0.095f }, Quat::identity());
        wb.addOrientedBox(bWood, { 0.0f, 1.48f, 0.0f }, { 0.34f,  0.045f, 0.075f }, Quat::identity());
        wb.addOrientedBox(bWood, { 0.0f, 1.48f, 0.0f }, { 0.075f, 0.045f, 0.34f  }, Quat::identity());
        // Lantern tray platform
        wb.addOrientedBox(bWood, { 0.0f, 1.62f, 0.0f }, { 0.28f,  0.045f, 0.28f  }, Quat::identity());

        // Warm glowing amber rice-paper lamp core
        wb.addOrientedBox(bLamp, { 0.0f, 1.88f, 0.0f }, { 0.17f, 0.21f, 0.17f }, Quat::identity(), { 1.0f, 0.90f, 0.65f, 1.0f });

        // 4 dark vermilion corner lattice mullions around lamp
        for (int cx = -1; cx <= 1; cx += 2)
        {
            for (int cz = -1; cz <= 1; cz += 2)
            {
                wb.addOrientedBox(bWood, { cx * 0.185f, 1.88f, cz * 0.185f }, { 0.025f, 0.23f, 0.025f }, Quat::identity());
            }
        }

        // Sweeping double-tiered pagoda roof eaves + finial
        wb.addOrientedBox(bWood, { 0.0f, 2.13f, 0.0f }, { 0.44f, 0.035f, 0.44f }, Quat::identity());
        wb.addOrientedBox(bWood, { 0.0f, 2.20f, 0.0f }, { 0.32f, 0.042f, 0.32f }, Quat::identity());
        wb.addOrientedBox(bWood, { 0.0f, 2.28f, 0.0f }, { 0.18f, 0.045f, 0.18f }, Quat::identity());
        wb.addOrientedBox(bWood, { 0.0f, 2.37f, 0.0f }, { 0.06f, 0.065f, 0.06f }, Quat::identity());

        return wb.finalize("StoneLantern");
    }

    // -------------------------------------------------------------------------
    // 15. Sculpted Stratified Terraced Cliff Bluff / Cavern Overhang Slab
    // -------------------------------------------------------------------------
    std::unique_ptr<Mesh> WorldMeshFactory::createTerracedCliff(f32 width, f32 height, f32 depth, u32 seed)
    {
        WorldBuilder wb;
        const u32 bRock = wb.bucket("CliffRock", "PainterlyOchreCliff");

        // Sculpt 4 stacked stratified geological rock ledges with chiselled overhang faces!
        const int layers = 4;
        for (int l = 0; l < layers; ++l)
        {
            const f32 t = static_cast<f32>(l) / static_cast<f32>(layers - 1);
            const f32 yCenter = (t - 0.5f) * height * 0.78f;
            const f32 xOff = (WorldBuilder::hash3(static_cast<f32>(l), 1.3f, 2.7f, seed) - 0.5f) * width * 0.14f;
            const f32 zOff = (l == layers - 1) ? depth * 0.10f : (WorldBuilder::hash3(3.1f, static_cast<f32>(l), 4.9f, seed) - 0.5f) * depth * 0.12f;
            const Vec3 radii{
                width  * (0.50f + 0.06f * std::sin(t * kPi)),
                height * (0.28f - 0.03f * t),
                depth  * (0.48f + 0.08f * t)
            };
            const f32 vDark = 0.72f + 0.16f * t;
            const f32 vLit  = 0.90f + 0.10f * t;
            wb.addDisplacedSphere(
                bRock, { xOff, yCenter, zOff }, radii,
                16, 10, 1.9f, 0.20f, seed + static_cast<u32>(l * 53),
                { vDark, vDark * 0.94f, vDark * 0.86f, 1.0f },
                { vLit,  vLit  * 0.97f, vLit  * 0.92f, 1.0f },
                true);
        }

        return wb.finalize("TerracedCliff");
    }

    // -------------------------------------------------------------------------
    // 16. Mossy Carved Stone Staircase Flight (Weathered Mountain Path Steps)
    // -------------------------------------------------------------------------
    std::unique_ptr<Mesh> WorldMeshFactory::createStoneStairs(u32 steps, f32 width, f32 rise, f32 run)
    {
        WorldBuilder wb;
        const u32 bSteps = wb.bucket("StoneStairSteps", "MossyStoneSteps");
        steps = std::clamp(steps, 2u, 24u);

        for (u32 s = 0; s < steps; ++s)
        {
            const f32 sf = static_cast<f32>(s);
            const f32 yTop = (sf + 1.0f) * rise;
            const f32 zMid = sf * run;
            // Split each step into 2-3 slightly irregular hand-laid weathered stone slabs
            const f32 halfW = width * 0.5f;
            const f32 split = (s % 2 == 0) ? -0.18f * halfW : 0.22f * halfW;

            const f32 wL = (split - (-halfW)) * 0.5f;
            const f32 xL = -halfW + wL;
            const f32 wR = (halfW - split) * 0.5f;
            const f32 xR = split + wR;

            const f32 jitterL = (s % 3 == 0 ? 0.014f : -0.010f);
            const f32 jitterR = (s % 2 == 0 ? -0.012f : 0.015f);
            const f32 shadeL = 0.86f + 0.10f * static_cast<f32>(s % 3) * 0.5f;
            const f32 shadeR = 0.84f + 0.12f * static_cast<f32>((s + 1) % 3) * 0.5f;

            wb.addOrientedBox(bSteps,
                { xL, yTop * 0.5f + jitterL, zMid },
                { (std::max)(0.2f, wL - 0.025f), yTop * 0.5f, run * 0.52f },
                Quat::fromEulerDeg({ 0.0f, jitterL * 40.0f, 0.0f }),
                { shadeL, shadeL * 1.02f, shadeL * 0.96f, 1.0f });

            wb.addOrientedBox(bSteps,
                { xR, yTop * 0.5f + jitterR, zMid },
                { (std::max)(0.2f, wR - 0.025f), yTop * 0.5f, run * 0.52f },
                Quat::fromEulerDeg({ 0.0f, jitterR * 35.0f, 0.0f }),
                { shadeR, shadeR * 1.03f, shadeR * 0.95f, 1.0f });

            // Low weathered flanking stone kerb blocks every other step
            if (s % 2 == 0)
            {
                wb.addOrientedBox(bSteps,
                    { -halfW - 0.16f, yTop * 0.5f + 0.10f, zMid + run * 0.2f },
                    { 0.15f, yTop * 0.5f + 0.10f, run * 0.88f },
                    Quat::identity(),
                    { 0.78f, 0.86f, 0.74f, 1.0f });
                wb.addOrientedBox(bSteps,
                    {  halfW + 0.16f, yTop * 0.5f + 0.10f, zMid + run * 0.2f },
                    { 0.15f, yTop * 0.5f + 0.10f, run * 0.88f },
                    Quat::identity(),
                    { 0.78f, 0.86f, 0.74f, 1.0f });
            }
        }

        return wb.finalize("StoneStairs");
    }
}
