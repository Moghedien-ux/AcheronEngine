#include <Acheron/Assets/PrimitiveFactory.h>
#include <cmath>

namespace acheron
{
    namespace
    {
        f32 hash2D(i32 x, i32 z, u32 seed) noexcept
        {
            u32 h = static_cast<u32>(x * 374761393 + z * 668265263) ^ (seed * 1274126177u);
            h = (h ^ (h >> 13)) * 1274126177u;
            h = h ^ (h >> 16);
            return static_cast<f32>(h & 0x00FFFFFFu) / static_cast<f32>(0x01000000u);
        }

        f32 valueNoise2D(f32 x, f32 z, u32 seed) noexcept
        {
            const i32 ix = static_cast<i32>(std::floor(x));
            const i32 iz = static_cast<i32>(std::floor(z));
            const f32 fx = x - static_cast<f32>(ix);
            const f32 fz = z - static_cast<f32>(iz);
            const f32 ux = fx * fx * (3.0f - 2.0f * fx);
            const f32 uz = fz * fz * (3.0f - 2.0f * fz);

            const f32 a = hash2D(ix,     iz,     seed);
            const f32 b = hash2D(ix + 1, iz,     seed);
            const f32 c = hash2D(ix,     iz + 1, seed);
            const f32 d = hash2D(ix + 1, iz + 1, seed);

            return (a + (b - a) * ux) + ((c + (d - c) * ux) - (a + (b - a) * ux)) * uz;
        }

        f32 fbmNoise(f32 x, f32 z, u32 seed) noexcept
        {
            f32 total = 0.0f;
            f32 amp = 0.5f;
            f32 freq = 1.0f;
            for (int o = 0; o < 5; ++o)
            {
                total += valueNoise2D(x * freq, z * freq, seed + static_cast<u32>(o * 97)) * amp;
                freq *= 2.07f;
                amp *= 0.48f;
            }
            return total;
        }
    }

    std::unique_ptr<Mesh> PrimitiveFactory::createCube(f32 size)
    {
        auto mesh = std::make_unique<Mesh>("Cube");
        const f32 h = size * 0.5f;
        const Vec4 w{ 1.0f, 1.0f, 1.0f, 1.0f };

        // All 6 faces strictly LH clockwise outward-facing: dot(cross(v1-v0, v2-v0), N) > 0
        std::vector<Vertex> v = {
            // Front (-Z)
            { { -h, -h, -h }, {  0,  0, -1 }, {  1, 0,  0, 1 }, { 0, 1 }, w },
            { { -h,  h, -h }, {  0,  0, -1 }, {  1, 0,  0, 1 }, { 0, 0 }, w },
            { {  h,  h, -h }, {  0,  0, -1 }, {  1, 0,  0, 1 }, { 1, 0 }, w },
            { {  h, -h, -h }, {  0,  0, -1 }, {  1, 0,  0, 1 }, { 1, 1 }, w },
            // Back (+Z)
            { {  h, -h,  h }, {  0,  0,  1 }, { -1, 0,  0, 1 }, { 0, 1 }, w },
            { {  h,  h,  h }, {  0,  0,  1 }, { -1, 0,  0, 1 }, { 0, 0 }, w },
            { { -h,  h,  h }, {  0,  0,  1 }, { -1, 0,  0, 1 }, { 1, 0 }, w },
            { { -h, -h,  h }, {  0,  0,  1 }, { -1, 0,  0, 1 }, { 1, 1 }, w },
            // Top (+Y)
            { { -h,  h, -h }, {  0,  1,  0 }, {  1, 0,  0, 1 }, { 0, 1 }, w },
            { { -h,  h,  h }, {  0,  1,  0 }, {  1, 0,  0, 1 }, { 0, 0 }, w },
            { {  h,  h,  h }, {  0,  1,  0 }, {  1, 0,  0, 1 }, { 1, 0 }, w },
            { {  h,  h, -h }, {  0,  1,  0 }, {  1, 0,  0, 1 }, { 1, 1 }, w },
            // Bottom (-Y)
            { { -h, -h,  h }, {  0, -1,  0 }, {  1, 0,  0, 1 }, { 0, 1 }, w },
            { { -h, -h, -h }, {  0, -1,  0 }, {  1, 0,  0, 1 }, { 0, 0 }, w },
            { {  h, -h, -h }, {  0, -1,  0 }, {  1, 0,  0, 1 }, { 1, 0 }, w },
            { {  h, -h,  h }, {  0, -1,  0 }, {  1, 0,  0, 1 }, { 1, 1 }, w },
            // Left (-X)
            { { -h, -h,  h }, { -1,  0,  0 }, {  0, 0, -1, 1 }, { 0, 1 }, w },
            { { -h,  h,  h }, { -1,  0,  0 }, {  0, 0, -1, 1 }, { 0, 0 }, w },
            { { -h,  h, -h }, { -1,  0,  0 }, {  0, 0, -1, 1 }, { 1, 0 }, w },
            { { -h, -h, -h }, { -1,  0,  0 }, {  0, 0, -1, 1 }, { 1, 1 }, w },
            // Right (+X)
            { {  h, -h, -h }, {  1,  0,  0 }, {  0, 0,  1, 1 }, { 0, 1 }, w },
            { {  h,  h, -h }, {  1,  0,  0 }, {  0, 0,  1, 1 }, { 0, 0 }, w },
            { {  h,  h,  h }, {  1,  0,  0 }, {  0, 0,  1, 1 }, { 1, 0 }, w },
            { {  h, -h,  h }, {  1,  0,  0 }, {  0, 0,  1, 1 }, { 1, 1 }, w },
        };

        std::vector<u32> idx;
        idx.reserve(36);
        for (u32 f = 0; f < 6; ++f)
        {
            const u32 b = f * 4;
            idx.insert(idx.end(), { b, b + 1, b + 2, b, b + 2, b + 3 });
        }

        mesh->setGeometry(std::move(v), std::move(idx));
        mesh->calculateTangents();
        return mesh;
    }

    std::unique_ptr<Mesh> PrimitiveFactory::createSphere(f32 radius, u32 slices, u32 stacks)
    {
        auto mesh = std::make_unique<Mesh>("Sphere");
        std::vector<Vertex> verts;
        std::vector<u32> idx;
        verts.reserve(static_cast<usize>(stacks + 1) * (slices + 1));

        for (u32 st = 0; st <= stacks; ++st)
        {
            const f32 phi = static_cast<f32>(st) * (kPi / static_cast<f32>(stacks));
            const f32 sinP = std::sin(phi);
            const f32 cosP = std::cos(phi);

            for (u32 sl = 0; sl <= slices; ++sl)
            {
                const f32 theta = static_cast<f32>(sl) * (kTwoPi / static_cast<f32>(slices));
                const f32 sinT = std::sin(theta);
                const f32 cosT = std::cos(theta);

                const Vec3 n{ sinP * cosT, cosP, sinP * sinT };
                Vertex v{};
                v.position = n * radius;
                v.normal   = n;
                v.texCoord = { static_cast<f32>(sl) / static_cast<f32>(slices),
                               static_cast<f32>(st) / static_cast<f32>(stacks) };
                verts.push_back(v);
            }
        }

        for (u32 st = 0; st < stacks; ++st)
        {
            for (u32 sl = 0; sl < slices; ++sl)
            {
                const u32 first  = st * (slices + 1) + sl;
                const u32 second = first + slices + 1;

                // Verified LH outward CW winding
                idx.push_back(first);
                idx.push_back(first + 1);
                idx.push_back(second);

                idx.push_back(first + 1);
                idx.push_back(second + 1);
                idx.push_back(second);
            }
        }

        mesh->setGeometry(std::move(verts), std::move(idx));
        mesh->calculateTangents();
        return mesh;
    }

    std::unique_ptr<Mesh> PrimitiveFactory::createCylinder(f32 radius, f32 height, u32 slices)
    {
        auto mesh = std::make_unique<Mesh>("Cylinder");
        std::vector<Vertex> verts;
        std::vector<u32> idx;
        const f32 halfH = height * 0.5f;

        // Side wall
        for (u32 i = 0; i <= slices; ++i)
        {
            const f32 theta = static_cast<f32>(i) * (kTwoPi / static_cast<f32>(slices));
            const f32 c = std::cos(theta), s = std::sin(theta);
            const Vec3 n{ c, 0.0f, s };
            const f32 u = static_cast<f32>(i) / static_cast<f32>(slices);

            verts.push_back({ { radius * c,  halfH, radius * s }, n, {}, { u, 0.0f }, { 1, 1, 1, 1 } });
            verts.push_back({ { radius * c, -halfH, radius * s }, n, {}, { u, 1.0f }, { 1, 1, 1, 1 } });
        }
        for (u32 i = 0; i < slices; ++i)
        {
            const u32 i0 = i * 2, i1 = i0 + 1, i2 = i0 + 2, i3 = i0 + 3;
            idx.insert(idx.end(), { i0, i2, i1, i2, i3, i1 });
        }

        // Top Cap (+Y)
        const u32 topCenter = static_cast<u32>(verts.size());
        verts.push_back({ { 0, halfH, 0 }, { 0, 1, 0 }, {}, { 0.5f, 0.5f }, { 1, 1, 1, 1 } });
        for (u32 i = 0; i <= slices; ++i)
        {
            const f32 theta = static_cast<f32>(i) * (kTwoPi / static_cast<f32>(slices));
            const f32 c = std::cos(theta), s = std::sin(theta);
            verts.push_back({ { radius * c, halfH, radius * s }, { 0, 1, 0 }, {}, { 0.5f + 0.5f * c, 0.5f + 0.5f * s }, { 1, 1, 1, 1 } });
        }
        for (u32 i = 0; i < slices; ++i)
        {
            idx.insert(idx.end(), { topCenter, topCenter + 2 + i, topCenter + 1 + i });
        }

        // Bottom Cap (-Y)
        const u32 botCenter = static_cast<u32>(verts.size());
        verts.push_back({ { 0, -halfH, 0 }, { 0, -1, 0 }, {}, { 0.5f, 0.5f }, { 1, 1, 1, 1 } });
        for (u32 i = 0; i <= slices; ++i)
        {
            const f32 theta = static_cast<f32>(i) * (kTwoPi / static_cast<f32>(slices));
            const f32 c = std::cos(theta), s = std::sin(theta);
            verts.push_back({ { radius * c, -halfH, radius * s }, { 0, -1, 0 }, {}, { 0.5f + 0.5f * c, 0.5f + 0.5f * s }, { 1, 1, 1, 1 } });
        }
        for (u32 i = 0; i < slices; ++i)
        {
            idx.insert(idx.end(), { botCenter, botCenter + 1 + i, botCenter + 2 + i });
        }

        mesh->setGeometry(std::move(verts), std::move(idx));
        mesh->calculateTangents();
        return mesh;
    }

    std::unique_ptr<Mesh> PrimitiveFactory::createCapsule(f32 radius, f32 cylinderHeight, u32 slices, u32 stacks)
    {
        auto mesh = std::make_unique<Mesh>("Capsule");
        std::vector<Vertex> verts;
        std::vector<u32> idx;
        const f32 halfH = cylinderHeight * 0.5f;

        // Top hemisphere (phi: 0 .. pi/2)
        for (u32 st = 0; st <= stacks; ++st)
        {
            const f32 phi = static_cast<f32>(st) * (kHalfPi / static_cast<f32>(stacks));
            const f32 sinP = std::sin(phi), cosP = std::cos(phi);
            for (u32 sl = 0; sl <= slices; ++sl)
            {
                const f32 theta = static_cast<f32>(sl) * (kTwoPi / static_cast<f32>(slices));
                const Vec3 n{ sinP * std::cos(theta), cosP, sinP * std::sin(theta) };
                verts.push_back({ n * radius + Vec3{ 0, halfH, 0 }, n, {},
                    { static_cast<f32>(sl) / slices, static_cast<f32>(st) / (stacks * 2.0f) }, { 1, 1, 1, 1 } });
            }
        }

        // Bottom hemisphere (phi: pi/2 .. pi)
        for (u32 st = 0; st <= stacks; ++st)
        {
            const f32 phi = kHalfPi + static_cast<f32>(st) * (kHalfPi / static_cast<f32>(stacks));
            const f32 sinP = std::sin(phi), cosP = std::cos(phi);
            for (u32 sl = 0; sl <= slices; ++sl)
            {
                const f32 theta = static_cast<f32>(sl) * (kTwoPi / static_cast<f32>(slices));
                const Vec3 n{ sinP * std::cos(theta), cosP, sinP * std::sin(theta) };
                verts.push_back({ n * radius - Vec3{ 0, halfH, 0 }, n, {},
                    { static_cast<f32>(sl) / slices, 0.5f + static_cast<f32>(st) / (stacks * 2.0f) }, { 1, 1, 1, 1 } });
            }
        }

        const u32 totalRings = stacks * 2 + 1;
        for (u32 r = 0; r < totalRings; ++r)
        {
            for (u32 sl = 0; sl < slices; ++sl)
            {
                const u32 first  = r * (slices + 1) + sl;
                const u32 second = first + slices + 1;
                idx.insert(idx.end(), { first, first + 1, second, first + 1, second + 1, second });
            }
        }

        mesh->setGeometry(std::move(verts), std::move(idx));
        mesh->calculateTangents();
        return mesh;
    }

    std::unique_ptr<Mesh> PrimitiveFactory::createCone(f32 radius, f32 height, u32 slices)
    {
        auto mesh = std::make_unique<Mesh>("Cone");
        std::vector<Vertex> verts;
        std::vector<u32> idx;
        const f32 halfH = height * 0.5f;

        // Per-slice apex vertices for smooth side normals
        for (u32 i = 0; i <= slices; ++i)
        {
            const f32 theta = static_cast<f32>(i) * (kTwoPi / static_cast<f32>(slices));
            const f32 c = std::cos(theta), s = std::sin(theta);
            const Vec3 n = Vec3{ c, radius / height, s }.normalized();
            const f32 u = static_cast<f32>(i) / static_cast<f32>(slices);

            verts.push_back({ { 0, halfH, 0 }, n, {}, { u, 0.0f }, { 1, 1, 1, 1 } });
            verts.push_back({ { radius * c, -halfH, radius * s }, n, {}, { u, 1.0f }, { 1, 1, 1, 1 } });
        }
        for (u32 i = 0; i < slices; ++i)
        {
            const u32 a0 = i * 2, b0 = a0 + 1, b1 = a0 + 3;
            idx.insert(idx.end(), { a0, b1, b0 });
        }

        const u32 botCenter = static_cast<u32>(verts.size());
        verts.push_back({ { 0, -halfH, 0 }, { 0, -1, 0 }, {}, { 0.5f, 0.5f }, { 1, 1, 1, 1 } });
        for (u32 i = 0; i <= slices; ++i)
        {
            const f32 theta = static_cast<f32>(i) * (kTwoPi / static_cast<f32>(slices));
            const f32 c = std::cos(theta), s = std::sin(theta);
            verts.push_back({ { radius * c, -halfH, radius * s }, { 0, -1, 0 }, {}, { 0.5f + 0.5f * c, 0.5f + 0.5f * s }, { 1, 1, 1, 1 } });
        }
        for (u32 i = 0; i < slices; ++i)
        {
            idx.insert(idx.end(), { botCenter, botCenter + 1 + i, botCenter + 2 + i });
        }

        mesh->setGeometry(std::move(verts), std::move(idx));
        mesh->calculateTangents();
        return mesh;
    }

    std::unique_ptr<Mesh> PrimitiveFactory::createTorus(f32 majorRadius, f32 minorRadius, u32 segments, u32 tubeSegments)
    {
        auto mesh = std::make_unique<Mesh>("Torus");
        std::vector<Vertex> verts;
        std::vector<u32> idx;

        for (u32 i = 0; i <= segments; ++i)
        {
            const f32 u = static_cast<f32>(i) * (kTwoPi / static_cast<f32>(segments));
            const f32 cu = std::cos(u), su = std::sin(u);
            for (u32 j = 0; j <= tubeSegments; ++j)
            {
                const f32 v = static_cast<f32>(j) * (kTwoPi / static_cast<f32>(tubeSegments));
                const f32 cv = std::cos(v), sv = std::sin(v);

                const f32 r = majorRadius + minorRadius * cv;
                const Vec3 pos{ r * cu, minorRadius * sv, r * su };
                const Vec3 n{ cv * cu, sv, cv * su };
                const Vec2 uv{ static_cast<f32>(i) / segments * 3.0f, static_cast<f32>(j) / tubeSegments };
                verts.push_back({ pos, n, {}, uv, { 1, 1, 1, 1 } });
            }
        }

        for (u32 i = 0; i < segments; ++i)
        {
            for (u32 j = 0; j < tubeSegments; ++j)
            {
                const u32 first  = i * (tubeSegments + 1) + j;
                const u32 second = first + tubeSegments + 1;
                idx.insert(idx.end(), { first, first + 1, second, first + 1, second + 1, second });
            }
        }

        mesh->setGeometry(std::move(verts), std::move(idx));
        mesh->calculateTangents();
        return mesh;
    }

    std::unique_ptr<Mesh> PrimitiveFactory::createPlane(f32 width, f32 depth, u32 subDivX, u32 subDivZ)
    {
        auto mesh = std::make_unique<Mesh>("Plane");
        std::vector<Vertex> verts;
        std::vector<u32> idx;
        const f32 halfW = width * 0.5f, halfD = depth * 0.5f;

        for (u32 z = 0; z <= subDivZ; ++z)
        {
            const f32 vz = static_cast<f32>(z) / static_cast<f32>(subDivZ);
            for (u32 x = 0; x <= subDivX; ++x)
            {
                const f32 vx = static_cast<f32>(x) / static_cast<f32>(subDivX);
                verts.push_back({
                    { -halfW + vx * width, 0.0f, -halfD + vz * depth },
                    { 0.0f, 1.0f, 0.0f },
                    { 1.0f, 0.0f, 0.0f, 1.0f },
                    { vx, vz },
                    { 1, 1, 1, 1 }
                });
            }
        }

        for (u32 z = 0; z < subDivZ; ++z)
        {
            for (u32 x = 0; x < subDivX; ++x)
            {
                const u32 r0 = z * (subDivX + 1) + x;
                const u32 r1 = r0 + (subDivX + 1);
                idx.insert(idx.end(), { r0, r1, r0 + 1, r0 + 1, r1, r1 + 1 });
            }
        }

        mesh->setGeometry(std::move(verts), std::move(idx));
        mesh->calculateTangents();
        return mesh;
    }

    std::unique_ptr<Mesh> PrimitiveFactory::createTerrain(f32 width, f32 depth, u32 resolution, f32 maxHeight, u32 seed)
    {
        auto mesh = std::make_unique<Mesh>("Terrain");
        std::vector<Vertex> verts;
        std::vector<u32> idx;
        verts.reserve(static_cast<usize>(resolution + 1) * (resolution + 1));

        const f32 halfW = width * 0.5f;
        const f32 halfD = depth * 0.5f;

        for (u32 z = 0; z <= resolution; ++z)
        {
            const f32 vz = static_cast<f32>(z) / static_cast<f32>(resolution);
            const f32 wz = -halfD + vz * depth;
            for (u32 x = 0; x <= resolution; ++x)
            {
                const f32 vx = static_cast<f32>(x) / static_cast<f32>(resolution);
                const f32 wx = -halfW + vx * width;

                // Flat central amphitheater + rolling foothills around perimeter
                const f32 distFromCenter = std::sqrt(wx * wx + wz * wz);
                const f32 valleyMask = std::clamp((distFromCenter - 8.0f) / 14.0f, 0.0f, 1.0f);
                const f32 smoothMask = valleyMask * valleyMask * (3.0f - 2.0f * valleyMask);

                const f32 n = fbmNoise(wx * 0.06f + 12.3f, wz * 0.06f - 7.1f, seed);
                const f32 y = (n * n) * maxHeight * smoothMask;

                // Vertex color biome tinting (grass valley -> rocky slope -> snow peak)
                const f32 hNorm = std::clamp(y / (std::max)(maxHeight, 0.1f), 0.0f, 1.0f);
                Vec3 biomeCol;
                if (hNorm < 0.25f)
                    biomeCol = Vec3::lerp({ 0.24f, 0.34f, 0.19f }, { 0.36f, 0.34f, 0.26f }, hNorm / 0.25f);
                else if (hNorm < 0.65f)
                    biomeCol = Vec3::lerp({ 0.36f, 0.34f, 0.26f }, { 0.45f, 0.44f, 0.43f }, (hNorm - 0.25f) / 0.4f);
                else
                    biomeCol = Vec3::lerp({ 0.45f, 0.44f, 0.43f }, { 0.88f, 0.90f, 0.94f }, (hNorm - 0.65f) / 0.35f);

                verts.push_back({
                    { wx, y, wz },
                    { 0.0f, 1.0f, 0.0f },
                    { 1.0f, 0.0f, 0.0f, 1.0f },
                    { vx * 12.0f, vz * 12.0f },
                    Vec4(biomeCol, 1.0f)
                });
            }
        }

        for (u32 z = 0; z < resolution; ++z)
        {
            for (u32 x = 0; x < resolution; ++x)
            {
                const u32 r0 = z * (resolution + 1) + x;
                const u32 r1 = r0 + (resolution + 1);
                idx.insert(idx.end(), { r0, r1, r0 + 1, r0 + 1, r1, r1 + 1 });
            }
        }

        mesh->setGeometry(std::move(verts), std::move(idx));
        mesh->calculateNormals();
        mesh->calculateTangents();
        return mesh;
    }
}
