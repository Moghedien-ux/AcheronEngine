#include <Acheron/Assets/AssetManager.h>
#include <Acheron/Assets/ObjLoader.h>
#include <Acheron/Assets/PrimitiveFactory.h>
#include <Acheron/Assets/WorldMeshFactory.h>
#include <Acheron/Core/Logger.h>
#include <algorithm>
#include <cmath>
#include <filesystem>

namespace acheron
{
    namespace
    {
        u8 toByte(f32 v) noexcept
        {
            return static_cast<u8>(std::clamp(v * 255.0f, 0.0f, 255.0f));
        }

        f32 hash2(i32 x, i32 y, u32 seed) noexcept
        {
            u32 h = static_cast<u32>(x * 374761393 + y * 668265263) ^ seed;
            h = (h ^ (h >> 13)) * 1274126177u;
            return static_cast<f32>((h ^ (h >> 16)) & 0xFFFFu) / 65535.0f;
        }

        f32 tileNoise(f32 u, f32 v, f32 period, u32 seed) noexcept
        {
            const f32 px = u * period;
            const f32 py = v * period;
            const i32 p = (std::max)(1, static_cast<i32>(period));
            const i32 x0 = (static_cast<i32>(std::floor(px)) % p + p) % p;
            const i32 y0 = (static_cast<i32>(std::floor(py)) % p + p) % p;
            const i32 x1 = (x0 + 1) % p;
            const i32 y1 = (y0 + 1) % p;
            const f32 fx = px - std::floor(px);
            const f32 fy = py - std::floor(py);
            const f32 sx = fx * fx * (3.0f - 2.0f * fx);
            const f32 sy = fy * fy * (3.0f - 2.0f * fy);
            const f32 a = hash2(x0, y0, seed), b = hash2(x1, y0, seed);
            const f32 c = hash2(x0, y1, seed), d = hash2(x1, y1, seed);
            return (a + (b - a) * sx) * (1.0f - sy) + (c + (d - c) * sx) * sy;
        }

        f32 tileFbm(f32 u, f32 v, f32 basePeriod, u32 seed) noexcept
        {
            f32 sum = 0.0f, amp = 0.5f, p = basePeriod;
            for (int o = 0; o < 4; ++o)
            {
                sum += tileNoise(u, v, p, seed + static_cast<u32>(o * 71)) * amp;
                p *= 2.0f;
                amp *= 0.5f;
            }
            return sum;
        }

        std::vector<u8> heightToNormalMap(const std::vector<f32>& h, u32 size, f32 strength)
        {
            std::vector<u8> out(static_cast<usize>(size) * size * 4);
            auto sample = [&](i32 x, i32 y) -> f32 {
                const u32 wx = static_cast<u32>((x % static_cast<i32>(size) + static_cast<i32>(size)) % static_cast<i32>(size));
                const u32 wy = static_cast<u32>((y % static_cast<i32>(size) + static_cast<i32>(size)) % static_cast<i32>(size));
                return h[static_cast<usize>(wy) * size + wx];
            };

            for (u32 y = 0; y < size; ++y)
            {
                for (u32 x = 0; x < size; ++x)
                {
                    const f32 dx = (sample(static_cast<i32>(x) + 1, static_cast<i32>(y)) -
                                    sample(static_cast<i32>(x) - 1, static_cast<i32>(y))) * strength;
                    const f32 dy = (sample(static_cast<i32>(x), static_cast<i32>(y) + 1) -
                                    sample(static_cast<i32>(x), static_cast<i32>(y) - 1)) * strength;
                    const Vec3 n = Vec3{ -dx, -dy, 1.0f }.normalized();
                    const usize idx = (static_cast<usize>(y) * size + x) * 4;
                    out[idx + 0] = toByte(n.x * 0.5f + 0.5f);
                    out[idx + 1] = toByte(n.y * 0.5f + 0.5f);
                    out[idx + 2] = toByte(n.z * 0.5f + 0.5f);
                    out[idx + 3] = 255;
                }
            }
            return out;
        }

        // Hexagonal distance helper for sci-fi HexTechPanel procedural texture
        f32 hexEdgeDist(f32 x, f32 y) noexcept
        {
            const f32 s3 = 1.7320508f;
            const f32 rx = 1.0f, ry = s3;
            const f32 ax = std::fmod(x, rx) - 0.5f * rx;
            const f32 ay = std::fmod(y, ry) - 0.5f * ry;
            const f32 bx = std::fmod(x + 0.5f * rx, rx) - 0.5f * rx;
            const f32 by = std::fmod(y + 0.5f * ry, ry) - 0.5f * ry;

            const f32 gx = (ax * ax + ay * ay < bx * bx + by * by) ? std::abs(ax) : std::abs(bx);
            const f32 gy = (ax * ax + ay * ay < bx * bx + by * by) ? std::abs(ay) : std::abs(by);
            const f32 d  = (std::max)(gx * 0.5f + gy * (s3 * 0.5f), gx);
            return 0.5f - d;
        }
    }

    AssetManager::AssetManager(rhi::D3D12Device& device) : m_device(device) {}

    void AssetManager::initializeBuiltins()
    {
        generateProceduralTextures();

        registerMesh(PrimitiveFactory::createCube(1.0f));
        registerMesh(PrimitiveFactory::createSphere(0.5f, 40, 22));
        registerMesh(PrimitiveFactory::createCylinder(0.5f, 1.5f, 36));
        registerMesh(PrimitiveFactory::createCapsule(0.5f, 1.0f, 32, 12));
        registerMesh(PrimitiveFactory::createCone(0.5f, 1.5f, 36));
        registerMesh(PrimitiveFactory::createTorus(0.65f, 0.22f, 40, 22));
        registerMesh(PrimitiveFactory::createPlane(10.0f, 10.0f, 4, 4));
        registerMesh(PrimitiveFactory::createTerrain(80.0f, 80.0f, 96, 7.5f, 1337));

        // Register Sculpted Multi-Material World & Nature Meshes
        registerMesh(WorldMeshFactory::createAncientColumn(6.2f, 0.56f));
        registerMesh(WorldMeshFactory::createRuinedArch(5.4f, 5.8f, 0.85f));
        registerMesh(WorldMeshFactory::createRunicObelisk(5.2f));
        registerMesh(WorldMeshFactory::createOakTree(42));
        registerMesh(WorldMeshFactory::createPineTree(99));
        registerMesh(WorldMeshFactory::createSculptedBoulder(1.35f, 777));
        registerMesh(WorldMeshFactory::createBrazierStand());
        registerMesh(WorldMeshFactory::createAetherCrystalCluster(314));
        registerMesh(WorldMeshFactory::createRelicArtifact());
        registerMesh(WorldMeshFactory::createWaterSurface(120.0f, 120.0f, 72));
        registerMesh(WorldMeshFactory::createGrassTuft());
        registerMesh(WorldMeshFactory::createBlossomTree(108));
        registerMesh(WorldMeshFactory::createFloweringShrub(204));
        registerMesh(WorldMeshFactory::createStoneLantern());
        registerMesh(WorldMeshFactory::createTerracedCliff(10.0f, 6.5f, 6.0f, 512));
        registerMesh(WorldMeshFactory::createStoneStairs(8, 2.8f, 0.24f, 0.44f));

        // Register Sculpted 23-Bone Valkyrie Sentinel Hero + 7 Skeletal Clips
        auto sentinel = HumanoidRigFactory::createSentinelCharacter();
        registerMesh(std::move(sentinel.mesh));
        registerSkeleton(std::move(sentinel.skeleton));
        for (auto& clip : sentinel.clips)
        {
            registerAnimationClip(std::move(clip));
        }

        // Register Sculpted 17-Bone Aether Golem Guardian + 3 Skeletal Clips
        auto golem = HumanoidRigFactory::createAetherGolem();
        registerMesh(std::move(golem.mesh));
        registerSkeleton(std::move(golem.skeleton));
        for (auto& clip : golem.clips)
        {
            registerAnimationClip(std::move(clip));
        }

        createDefaultMaterials();
        ACH_LOG_INFO("Assets", "Built-in assets ready ({} meshes, {} skeletons, {} clips, {} textures, {} materials).",
            m_meshes.size(), m_skeletons.size(), m_clips.size(), m_textures.size(), m_materials.size());
    }

    std::pair<TextureHandle, TextureHandle> AssetManager::bakeProceduralTexture(const ProceduralTextureRecipe& recipe)
    {
        const u32 sz = std::clamp(recipe.resolution, 64u, 512u);
        std::vector<u8> albedo(static_cast<usize>(sz) * sz * 4);
        std::vector<f32> height(static_cast<usize>(sz) * sz, 0.5f);

        const f32 sc = (std::max)(1.0f, recipe.scale);
        for (u32 y = 0; y < sz; ++y)
        {
            const f32 v = static_cast<f32>(y) / static_cast<f32>(sz);
            for (u32 x = 0; x < sz; ++x)
            {
                const f32 u = static_cast<f32>(x) / static_cast<f32>(sz);
                f32 mixVal = 0.0f;
                f32 hVal   = 0.5f;

                switch (recipe.pattern)
                {
                    case ProceduralTexturePattern::Checkerboard:
                    {
                        const int cx = static_cast<int>(std::floor(u * sc * 2.0f));
                        const int cy = static_cast<int>(std::floor(v * sc * 2.0f));
                        mixVal = ((cx + cy) & 1) ? 1.0f : 0.0f;
                        hVal   = 0.35f + mixVal * 0.45f;
                        break;
                    }
                    case ProceduralTexturePattern::MarbleVeins:
                    {
                        const f32 n = tileFbm(u, v, sc, 412);
                        const f32 vein = std::pow(std::abs(std::sin((u * sc + n * 2.6f) * kPi)), 0.45f);
                        mixVal = 1.0f - vein;
                        hVal   = 0.5f + vein * 0.35f;
                        break;
                    }
                    case ProceduralTexturePattern::HexTechPanel:
                    {
                        const f32 edge = hexEdgeDist(u * sc * 2.0f + 10.0f, v * sc * 2.0f + 10.0f);
                        const bool groove = edge < 0.055f;
                        const f32 micro = tileNoise(u, v, sc * 8.0f, 619) * 0.08f;
                        mixVal = groove ? 0.92f : micro;
                        hVal   = groove ? 0.12f : (0.78f + micro);
                        break;
                    }
                    case ProceduralTexturePattern::PlasmaMarble:
                    {
                        const f32 n1 = tileFbm(u, v, sc, 809);
                        const f32 n2 = tileFbm(u + n1 * 0.25f, v - n1 * 0.25f, sc * 2.0f, 991);
                        mixVal = std::clamp(n2, 0.0f, 1.0f);
                        hVal   = n2;
                        break;
                    }
                    case ProceduralTexturePattern::Brick:
                    {
                        const f32 rowF = v * sc * 2.0f;
                        const int row  = static_cast<int>(std::floor(rowF));
                        const f32 ly   = rowF - std::floor(rowF);
                        const f32 colF = u * sc + ((row & 1) ? 0.5f : 0.0f);
                        const f32 lx   = colF - std::floor(colF);
                        const bool mortar = (ly < 0.11f || lx < 0.06f);
                        const f32 grain = tileNoise(u, v, sc * 6.0f, 223) * 0.18f;
                        mixVal = mortar ? 1.0f : grain;
                        hVal   = mortar ? 0.15f : (0.8f + grain * 0.2f);
                        break;
                    }
                    case ProceduralTexturePattern::BrushedMetal:
                    {
                        const f32 streak = tileNoise(0.25f, v, sc * 20.0f, 515);
                        const f32 fine   = tileNoise(u, v * 4.0f, sc * 4.0f, 616);
                        mixVal = std::clamp(streak * 0.65f + fine * 0.35f, 0.0f, 1.0f);
                        hVal   = mixVal;
                        break;
                    }
                    case ProceduralTexturePattern::CarbonFiber:
                    {
                        const int cx = static_cast<int>(std::floor(u * sc * 6.0f)) & 1;
                        const int cy = static_cast<int>(std::floor(v * sc * 6.0f)) & 1;
                        const f32 lx = std::fmod(u * sc * 6.0f, 1.0f);
                        const f32 ly = std::fmod(v * sc * 6.0f, 1.0f);
                        const f32 arch = ((cx ^ cy) == 0) ? std::sin(lx * kPi) : std::sin(ly * kPi);
                        mixVal = arch;
                        hVal   = arch;
                        break;
                    }
                    case ProceduralTexturePattern::WoodPlanks:
                    {
                        const f32 warp = tileNoise(u, v, sc * 2.0f, 311) * 0.2f;
                        const f32 rings = 0.5f + 0.5f * std::sin((v * sc * 4.0f + warp * 5.0f) * kTwoPi);
                        mixVal = rings;
                        hVal   = 0.5f + rings * 0.4f;
                        break;
                    }
                    default: // StudioGrid
                    {
                        const f32 gx = std::fmod(u * sc, 1.0f);
                        const f32 gy = std::fmod(v * sc, 1.0f);
                        const bool line = (gx < 0.04f || gy < 0.04f);
                        mixVal = line ? 1.0f : 0.0f;
                        hVal   = line ? 0.2f : 0.75f;
                        break;
                    }
                }

                const Vec3 col = Vec3::lerp(recipe.primaryColor, recipe.secondaryColor, mixVal);
                const usize idx = (static_cast<usize>(y) * sz + x) * 4;
                albedo[idx + 0] = toByte(col.x);
                albedo[idx + 1] = toByte(col.y);
                albedo[idx + 2] = toByte(col.z);
                albedo[idx + 3] = 255;
                height[static_cast<usize>(y) * sz + x] = hVal;
            }
        }

        const auto normal = heightToNormalMap(height, sz, recipe.bumpStrength);
        const std::string albName  = recipe.name + "_Albedo";
        const std::string normName = recipe.name + "_Normal";
        const std::wstring wAlb(albName.begin(), albName.end());
        const std::wstring wNorm(normName.begin(), normName.end());

        const auto hAlb  = registerTexture(albName, rhi::GpuTexture::createTexture2D(m_device, sz, sz, albedo.data(), true, true, wAlb));
        const auto hNorm = registerTexture(normName, rhi::GpuTexture::createTexture2D(m_device, sz, sz, normal.data(), false, true, wNorm));
        ACH_LOG_INFO("Assets", "Baked procedural texture '{}' ({}x{}).", recipe.name, sz, sz);
        return { hAlb, hNorm };
    }

    void AssetManager::generateProceduralTextures()
    {
        const u8 whitePx[4]  = { 255, 255, 255, 255 };
        m_whiteTex = registerTexture("White",
            rhi::GpuTexture::createTexture2D(m_device, 1, 1, whitePx, false, false, L"Tex_White"));

        const u8 normalPx[4] = { 128, 128, 255, 255 };
        m_flatNormalTex = registerTexture("FlatNormal",
            rhi::GpuTexture::createTexture2D(m_device, 1, 1, normalPx, false, false, L"Tex_FlatNormal"));

        constexpr u32 kSize = 512;

        // 1. Studio Grid Tile
        {
            std::vector<u8> albedo(kSize * kSize * 4), mr(kSize * kSize * 4);
            std::vector<f32> height(kSize * kSize);
            for (u32 y = 0; y < kSize; ++y)
            {
                for (u32 x = 0; x < kSize; ++x)
                {
                    const f32 u = static_cast<f32>(x) / kSize, v = static_cast<f32>(y) / kSize;
                    const bool majorBorder = (x < 4 || y < 4 || x >= kSize - 3 || y >= kSize - 3);
                    const bool subBorder   = ((x % 128) < 2 || (y % 128) < 2);
                    const bool checker     = (((x / 128) + (y / 128)) & 1) != 0;
                    const f32 micro        = tileNoise(u, v, 48.0f, 101) * 0.06f;

                    f32 lum = checker ? 0.52f : 0.44f, hVal = 0.7f + micro, rough = checker ? 0.58f : 0.64f, ao = 1.0f;
                    if (subBorder)   { lum = 0.28f; hVal = 0.35f; rough = 0.85f; ao = 0.85f; }
                    if (majorBorder) { lum = 0.18f; hVal = 0.10f; rough = 0.92f; ao = 0.70f; }

                    const usize idx = (static_cast<usize>(y) * kSize + x) * 4;
                    albedo[idx + 0] = toByte(lum + micro);
                    albedo[idx + 1] = toByte(lum * 1.02f + micro);
                    albedo[idx + 2] = toByte(lum * 1.06f + micro);
                    albedo[idx + 3] = 255;
                    height[static_cast<usize>(y) * kSize + x] = hVal;
                    mr[idx + 0] = toByte(ao); mr[idx + 1] = toByte(rough); mr[idx + 2] = 0; mr[idx + 3] = 255;
                }
            }
            auto norm = heightToNormalMap(height, kSize, 3.4f);
            registerTexture("GridTile_Albedo", rhi::GpuTexture::createTexture2D(m_device, kSize, kSize, albedo.data(), true, true, L"Tex_GridAlbedo"));
            registerTexture("GridTile_Normal", rhi::GpuTexture::createTexture2D(m_device, kSize, kSize, norm.data(), false, true, L"Tex_GridNormal"));
            registerTexture("GridTile_MR",     rhi::GpuTexture::createTexture2D(m_device, kSize, kSize, mr.data(), false, true, L"Tex_GridMR"));
        }

        // 2. Terracotta Brick (512x512)
        {
            std::vector<u8> albedo(kSize * kSize * 4), mr(kSize * kSize * 4);
            std::vector<f32> height(kSize * kSize);
            for (u32 y = 0; y < kSize; ++y)
            {
                const u32 row = y / 64, ly = y % 64;
                for (u32 x = 0; x < kSize; ++x)
                {
                    const u32 sx = (x + (row & 1 ? 64 : 0)) % kSize, col = sx / 128, lx = sx % 128;
                    const f32 u = static_cast<f32>(x) / kSize, v = static_cast<f32>(y) / kSize;
                    const f32 grain = tileNoise(u, v, 32.0f, 303) * 0.5f + tileNoise(u, v, 96.0f, 409) * 0.5f;
                    const bool mortar = (ly < 6 || lx < 6);
                    Vec3 c; f32 hVal, rough, ao;
                    if (mortar)
                    {
                        const f32 m = 0.54f + grain * 0.14f;
                        c = { m, m * 0.96f, m * 0.90f }; hVal = 0.14f + grain * 0.08f; rough = 0.95f; ao = 0.62f;
                    }
                    else
                    {
                        const f32 bv = hash2(static_cast<i32>(col), static_cast<i32>(row), 777);
                        c = Vec3{ 0.54f + bv * 0.18f, 0.24f + bv * 0.09f, 0.17f + bv * 0.06f } * (0.85f + grain * 0.3f);
                        const f32 bx = std::clamp(static_cast<f32>((std::min)(lx - 6, 127 - lx)) / 8.0f, 0.0f, 1.0f);
                        const f32 by = std::clamp(static_cast<f32>((std::min)(ly - 6, 63 - ly)) / 8.0f, 0.0f, 1.0f);
                        hVal = 0.6f + 0.3f * bx * by + grain * 0.12f; rough = 0.72f + grain * 0.16f; ao = 0.88f + 0.12f * bx * by;
                    }
                    const usize idx = (static_cast<usize>(y) * kSize + x) * 4;
                    albedo[idx] = toByte(c.x); albedo[idx + 1] = toByte(c.y); albedo[idx + 2] = toByte(c.z); albedo[idx + 3] = 255;
                    height[static_cast<usize>(y) * kSize + x] = hVal;
                    mr[idx] = toByte(ao); mr[idx + 1] = toByte(rough); mr[idx + 2] = 0; mr[idx + 3] = 255;
                }
            }
            auto norm = heightToNormalMap(height, kSize, 6.2f);
            registerTexture("Brick_Albedo", rhi::GpuTexture::createTexture2D(m_device, kSize, kSize, albedo.data(), true, true, L"Tex_BrickAlbedo"));
            registerTexture("Brick_Normal", rhi::GpuTexture::createTexture2D(m_device, kSize, kSize, norm.data(), false, true, L"Tex_BrickNormal"));
            registerTexture("Brick_MR",     rhi::GpuTexture::createTexture2D(m_device, kSize, kSize, mr.data(), false, true, L"Tex_BrickMR"));
        }

        // 3. Brushed Titanium / Forged Metal (512x512 with fine scratches)
        {
            std::vector<u8> albedo(kSize * kSize * 4), mr(kSize * kSize * 4);
            std::vector<f32> height(kSize * kSize);
            for (u32 y = 0; y < kSize; ++y)
            {
                const f32 streak = tileNoise(0.1f, static_cast<f32>(y) / kSize, 160.0f, 555);
                for (u32 x = 0; x < kSize; ++x)
                {
                    const f32 u = static_cast<f32>(x) / kSize, v = static_cast<f32>(y) / kSize;
                    const f32 fine    = tileNoise(u, v * 8.0f, 24.0f, 888);
                    const f32 micro   = tileNoise(u, v, 64.0f, 709) * 0.06f;
                    const f32 s = 0.72f + streak * 0.15f + fine * 0.08f + micro;
                    const usize idx = (static_cast<usize>(y) * kSize + x) * 4;
                    albedo[idx] = toByte(s); albedo[idx + 1] = toByte(s * 1.01f); albedo[idx + 2] = toByte(s * 1.04f); albedo[idx + 3] = 255;
                    height[static_cast<usize>(y) * kSize + x] = streak * 0.55f + fine * 0.35f + micro;
                    mr[idx] = 255; mr[idx + 1] = toByte(0.18f + streak * 0.17f + fine * 0.06f); mr[idx + 2] = 255; mr[idx + 3] = 255;
                }
            }
            auto norm = heightToNormalMap(height, kSize, 2.2f);
            registerTexture("BrushedMetal_Albedo", rhi::GpuTexture::createTexture2D(m_device, kSize, kSize, albedo.data(), true, true, L"Tex_MetalAlbedo"));
            registerTexture("BrushedMetal_Normal", rhi::GpuTexture::createTexture2D(m_device, kSize, kSize, norm.data(), false, true, L"Tex_MetalNormal"));
            registerTexture("BrushedMetal_MR",     rhi::GpuTexture::createTexture2D(m_device, kSize, kSize, mr.data(), false, true, L"Tex_MetalMR"));
        }

        // 4. Carbon Fiber (512x512)
        {
            std::vector<u8> albedo(kSize * kSize * 4), mr(kSize * kSize * 4);
            std::vector<f32> height(kSize * kSize);
            for (u32 y = 0; y < kSize; ++y)
            {
                for (u32 x = 0; x < kSize; ++x)
                {
                    const bool horiz = (((x / 16) ^ (y / 16)) & 1) == 0;
                    const f32 arch = horiz ? std::sin(static_cast<f32>(x % 16) / 16.0f * kPi) : std::sin(static_cast<f32>(y % 16) / 16.0f * kPi);
                    const f32 base = 0.08f + arch * 0.14f;
                    const usize idx = (static_cast<usize>(y) * kSize + x) * 4;
                    albedo[idx] = toByte(base); albedo[idx + 1] = toByte(base * 1.05f); albedo[idx + 2] = toByte(base * 1.12f); albedo[idx + 3] = 255;
                    height[static_cast<usize>(y) * kSize + x] = arch;
                    mr[idx] = toByte(0.75f + 0.25f * arch); mr[idx + 1] = toByte(0.22f + (1.0f - arch) * 0.28f); mr[idx + 2] = toByte(0.25f); mr[idx + 3] = 255;
                }
            }
            auto norm = heightToNormalMap(height, kSize, 4.2f);
            registerTexture("Carbon_Albedo", rhi::GpuTexture::createTexture2D(m_device, kSize, kSize, albedo.data(), true, true, L"Tex_CarbonAlbedo"));
            registerTexture("Carbon_Normal", rhi::GpuTexture::createTexture2D(m_device, kSize, kSize, norm.data(), false, true, L"Tex_CarbonNormal"));
            registerTexture("Carbon_MR",     rhi::GpuTexture::createTexture2D(m_device, kSize, kSize, mr.data(), false, true, L"Tex_CarbonMR"));
        }

        // 5. Hardwood Planks (512x512)
        {
            std::vector<u8> albedo(kSize * kSize * 4), mr(kSize * kSize * 4);
            std::vector<f32> height(kSize * kSize);
            for (u32 y = 0; y < kSize; ++y)
            {
                const u32 plank = y / 64, ly = y % 64;
                for (u32 x = 0; x < kSize; ++x)
                {
                    const f32 u = static_cast<f32>(x) / kSize, v = static_cast<f32>(y) / kSize;
                    const f32 warp = tileNoise(u, v, 8.0f, 919 + plank * 17) * 0.18f;
                    const f32 rings = 0.5f + 0.5f * std::sin((v * 18.0f + warp * 8.0f + static_cast<f32>(plank) * 1.7f) * kTwoPi);
                    const bool seam = (ly < 2 || ly >= 62 || ((x + plank * 193) % 256) < 2);
                    const f32 pTone = 0.85f + hash2(static_cast<i32>(plank), 3, 211) * 0.25f;
                    Vec3 col = Vec3::lerp({ 0.28f, 0.16f, 0.08f }, { 0.54f, 0.34f, 0.18f }, rings) * pTone;
                    f32 hVal = 0.7f + rings * 0.2f, rough = 0.42f + (1.0f - rings) * 0.25f, ao = 1.0f;
                    if (seam) { col *= 0.25f; hVal = 0.1f; rough = 0.92f; ao = 0.55f; }
                    const usize idx = (static_cast<usize>(y) * kSize + x) * 4;
                    albedo[idx] = toByte(col.x); albedo[idx + 1] = toByte(col.y); albedo[idx + 2] = toByte(col.z); albedo[idx + 3] = 255;
                    height[static_cast<usize>(y) * kSize + x] = hVal;
                    mr[idx] = toByte(ao); mr[idx + 1] = toByte(rough); mr[idx + 2] = 0; mr[idx + 3] = 255;
                }
            }
            auto norm = heightToNormalMap(height, kSize, 3.6f);
            registerTexture("Wood_Albedo", rhi::GpuTexture::createTexture2D(m_device, kSize, kSize, albedo.data(), true, true, L"Tex_WoodAlbedo"));
            registerTexture("Wood_Normal", rhi::GpuTexture::createTexture2D(m_device, kSize, kSize, norm.data(), false, true, L"Tex_WoodNormal"));
            registerTexture("Wood_MR",     rhi::GpuTexture::createTexture2D(m_device, kSize, kSize, mr.data(), false, true, L"Tex_WoodMR"));
        }

        // 6. Weathered Ashlar Limestone Blocks (512x512 — carved bevels, mortar & stone pitting for Ruins/Columns)
        {
            std::vector<u8> albedo(kSize * kSize * 4), mr(kSize * kSize * 4);
            std::vector<f32> height(kSize * kSize);
            for (u32 y = 0; y < kSize; ++y)
            {
                const u32 row = y / 128, ly = y % 128;
                for (u32 x = 0; x < kSize; ++x)
                {
                    const u32 sx = (x + (row & 1 ? 128 : 0)) % kSize, col = sx / 256, lx = sx % 256;
                    const f32 u = static_cast<f32>(x) / kSize, v = static_cast<f32>(y) / kSize;
                    const f32 fbm   = tileFbm(u, v, 8.0f, 431);
                    const f32 pits  = tileNoise(u, v, 64.0f, 617);
                    const f32 moss  = std::clamp((tileFbm(u, v, 4.0f, 829) - 0.52f) * 3.0f, 0.0f, 1.0f);
                    const bool mortar = (ly < 6 || lx < 6);
                    Vec3 c; f32 hVal, rough, ao;
                    if (mortar)
                    {
                        c = Vec3::lerp({ 0.34f, 0.32f, 0.28f }, { 0.22f, 0.30f, 0.16f }, moss * 0.65f);
                        hVal = 0.10f + fbm * 0.08f; rough = 0.96f; ao = 0.56f;
                    }
                    else
                    {
                        const f32 tone = 0.88f + hash2(static_cast<i32>(col), static_cast<i32>(row), 911) * 0.20f;
                        const f32 bx = std::clamp(static_cast<f32>((std::min)(lx - 6, 255 - lx)) / 12.0f, 0.0f, 1.0f);
                        const f32 by = std::clamp(static_cast<f32>((std::min)(ly - 6, 127 - ly)) / 12.0f, 0.0f, 1.0f);
                        const f32 pitDip = (pits < 0.18f) ? (0.18f - pits) * 1.4f : 0.0f;
                        c = Vec3::lerp({ 0.64f, 0.60f, 0.52f }, { 0.86f, 0.82f, 0.73f }, fbm) * tone;
                        c = Vec3::lerp(c, { 0.34f, 0.42f, 0.24f }, moss * (1.0f - by * 0.7f) * 0.40f);
                        hVal = 0.56f + 0.30f * bx * by + fbm * 0.14f - pitDip * 0.28f;
                        rough = std::clamp(0.66f + (1.0f - fbm) * 0.22f + pitDip * 0.20f, 0.40f, 0.96f);
                        ao = std::clamp(0.78f + 0.22f * bx * by - pitDip * 0.25f, 0.45f, 1.0f);
                    }
                    const usize idx = (static_cast<usize>(y) * kSize + x) * 4;
                    albedo[idx] = toByte(c.x); albedo[idx + 1] = toByte(c.y); albedo[idx + 2] = toByte(c.z); albedo[idx + 3] = 255;
                    height[static_cast<usize>(y) * kSize + x] = hVal;
                    mr[idx] = toByte(ao); mr[idx + 1] = toByte(rough); mr[idx + 2] = 0; mr[idx + 3] = 255;
                }
            }
            auto norm = heightToNormalMap(height, kSize, 6.8f);
            registerTexture("Limestone_Albedo", rhi::GpuTexture::createTexture2D(m_device, kSize, kSize, albedo.data(), true, true, L"Tex_LimestoneAlbedo"));
            registerTexture("Limestone_Normal", rhi::GpuTexture::createTexture2D(m_device, kSize, kSize, norm.data(), false, true, L"Tex_LimestoneNormal"));
            registerTexture("Limestone_MR",     rhi::GpuTexture::createTexture2D(m_device, kSize, kSize, mr.data(), false, true, L"Tex_LimestoneMR"));
        }

        // 7. Bake high-res 512x512 signature world & studio procedural PBR texture packs
        bakeProceduralTexture({ "HexTech",       ProceduralTexturePattern::HexTechPanel, { 0.11f, 0.13f, 0.18f }, { 0.14f, 0.74f, 0.88f }, 4.0f, 4.8f, 512 });
        bakeProceduralTexture({ "Marble",        ProceduralTexturePattern::MarbleVeins,  { 0.90f, 0.90f, 0.92f }, { 0.28f, 0.32f, 0.40f }, 4.0f, 2.2f, 512 });
        bakeProceduralTexture({ "Basalt",        ProceduralTexturePattern::PlasmaMarble, { 0.13f, 0.14f, 0.18f }, { 0.29f, 0.31f, 0.37f }, 6.0f, 5.6f, 512 });
        bakeProceduralTexture({ "AlpineStone",   ProceduralTexturePattern::PlasmaMarble, { 0.34f, 0.36f, 0.38f }, { 0.56f, 0.53f, 0.48f }, 5.0f, 6.0f, 512 });
        bakeProceduralTexture({ "Bark",          ProceduralTexturePattern::WoodPlanks,   { 0.20f, 0.14f, 0.08f }, { 0.38f, 0.26f, 0.16f }, 7.0f, 6.6f, 512 });
    }

    void AssetManager::createDefaultMaterials()
    {
        auto makeMat = [&](const std::string& name, Vec4 col, f32 met, f32 rough,
                           const std::string& albTex, const std::string& normTex, const std::string& mrTex,
                           Vec2 tiling = { 1, 1 }, Vec3 emissive = { 0, 0, 0 }, f32 emStr = 0.0f,
                           f32 clearcoat = 0.0f, f32 ccRough = 0.1f) -> Material& {
            Material m;
            m.name = name;
            m.baseColor = col;
            m.metallic = met;
            m.roughness = rough;
            m.clearcoat = clearcoat;
            m.clearcoatRoughness = ccRough;
            m.uvTiling = tiling;
            m.emissiveColor = emissive;
            m.emissiveStrength = emStr;
            m.albedoTexName = albTex;
            m.normalTexName = normTex;
            m.mrTexName = mrTex;
            m.albedoTexture = findTexture(albTex);
            m.normalTexture = findTexture(normTex);
            m.metallicRoughnessTexture = findTexture(mrTex);
            const auto h = createMaterial(std::move(m));
            return *getMaterial(h);
        };

        makeMat("StudioGrid",     { 0.90f, 0.92f, 0.95f, 1.0f }, 0.0f, 0.85f, "GridTile_Albedo",     "GridTile_Normal",     "GridTile_MR",     { 10.0f, 10.0f });
        makeMat("PolishedChrome", { 0.94f, 0.95f, 0.97f, 1.0f }, 1.0f, 0.08f, "White",               "FlatNormal",          "White");
        makeMat("BrushedGold",    { 1.00f, 0.78f, 0.34f, 1.0f }, 1.0f, 0.24f, "BrushedMetal_Albedo", "BrushedMetal_Normal", "BrushedMetal_MR", { 2.0f, 2.0f }, {0,0,0}, 0.0f, 0.35f, 0.12f);
        makeMat("BrushedSteel",   { 0.82f, 0.85f, 0.90f, 1.0f }, 1.0f, 0.32f, "BrushedMetal_Albedo", "BrushedMetal_Normal", "BrushedMetal_MR", { 2.0f, 2.0f });
        makeMat("Copper",         { 0.95f, 0.54f, 0.38f, 1.0f }, 1.0f, 0.22f, "BrushedMetal_Albedo", "BrushedMetal_Normal", "BrushedMetal_MR", { 2.0f, 2.0f });
        makeMat("TerracottaBrick",{ 1.00f, 1.00f, 1.00f, 1.0f }, 0.0f, 0.92f, "Brick_Albedo",        "Brick_Normal",        "Brick_MR",        { 1.5f, 1.5f });
        makeMat("Hardwood",       { 1.00f, 1.00f, 1.00f, 1.0f }, 0.0f, 0.85f, "Wood_Albedo",         "Wood_Normal",         "Wood_MR",         { 1.0f, 1.0f });
        makeMat("CarbonFiber",    { 0.42f, 0.46f, 0.52f, 1.0f }, 0.35f,0.68f, "Carbon_Albedo",       "Carbon_Normal",       "Carbon_MR",       { 3.0f, 3.0f }, {0,0,0}, 0.0f, 0.35f, 0.16f);
        makeMat("ObsidianHex",    { 1.00f, 1.00f, 1.00f, 1.0f }, 0.45f, 0.34f,"HexTech_Albedo",      "HexTech_Normal",      "White",           { 2.0f, 2.0f }, {0,0,0}, 0.0f, 0.5f, 0.14f);
        makeMat("WhiteMarble",    { 1.00f, 1.00f, 1.00f, 1.0f }, 0.0f, 0.18f, "Marble_Albedo",       "Marble_Normal",       "White",           { 2.0f, 2.0f }, {0,0,0}, 0.0f, 0.85f, 0.08f);
        auto& sentinelArmor = makeMat("SentinelArmor",  { 0.86f, 0.90f, 0.95f, 1.0f }, 0.88f, 0.22f,"BrushedMetal_Albedo", "BrushedMetal_Normal", "BrushedMetal_MR", { 2.0f, 2.0f }, {0,0,0}, 0.0f, 0.85f, 0.08f);
        sentinelArmor.anisotropy  = 0.45f;
        sentinelArmor.iridescence = 0.18f;
        makeMat("LacquerCrimson", { 0.82f, 0.08f, 0.12f, 1.0f }, 0.15f, 0.26f,"White",               "FlatNormal",          "White",           { 1.0f, 1.0f }, {0,0,0}, 0.0f, 1.00f, 0.06f);
        makeMat("CobaltCeramic",  { 0.14f, 0.45f, 0.92f, 1.0f }, 0.0f, 0.18f, "White",               "FlatNormal",          "White",           { 1.0f, 1.0f }, {0,0,0}, 0.0f, 0.65f, 0.10f);
        makeMat("CrimsonRubber",  { 0.86f, 0.16f, 0.18f, 1.0f }, 0.0f, 0.62f, "White",               "FlatNormal",          "White");
        makeMat("EmeraldGloss",   { 0.12f, 0.78f, 0.38f, 1.0f }, 0.0f, 0.22f, "White",               "FlatNormal",          "White",           { 1.0f, 1.0f }, {0,0,0}, 0.0f, 0.80f, 0.08f);
        makeMat("AmberPlastic",   { 0.96f, 0.54f, 0.10f, 1.0f }, 0.0f, 0.32f, "White",               "FlatNormal",          "White");

        // World Architectural, Nature, Foliage, Cloth, Terrain Splat & Water PBR Materials
        makeMat("CarvedLimestone",{ 0.94f, 0.90f, 0.82f, 1.0f }, 0.02f, 0.88f,"Limestone_Albedo",    "Limestone_Normal",    "Limestone_MR",    { 2.0f, 2.0f });
        makeMat("ObsidianBasalt", { 0.75f, 0.78f, 0.84f, 1.0f }, 0.22f, 0.52f,"Basalt_Albedo",       "Basalt_Normal",       "White",           { 2.0f, 2.0f }, {0,0,0}, 0.0f, 0.25f, 0.18f);
        makeMat("AlpineRock",     { 0.84f, 0.84f, 0.82f, 1.0f }, 0.02f, 0.86f,"AlpineStone_Albedo",  "AlpineStone_Normal",  "White",           { 2.0f, 2.0f });
        auto& forgedIron = makeMat("ForgedIron",     { 0.24f, 0.25f, 0.28f, 1.0f }, 0.92f, 0.44f,"BrushedMetal_Albedo", "BrushedMetal_Normal", "BrushedMetal_MR", { 2.0f, 2.0f });
        forgedIron.anisotropy = 0.55f;
        makeMat("TreeBark",       { 0.85f, 0.78f, 0.70f, 1.0f }, 0.00f, 0.92f,"Bark_Albedo",         "Bark_Normal",         "White",           { 2.0f, 3.0f });

        auto& cloth = makeMat("RoyalCrimsonCloth", { 0.74f, 0.10f, 0.14f, 1.0f }, 0.05f, 0.78f, "White", "FlatNormal", "White");
        cloth.doubleSided = true;
        cloth.subsurfaceStrength = 0.25f;
        cloth.sheenStrength = 0.78f;

        auto& oakLeaf = makeMat("LushFoliage", { 0.82f, 0.92f, 0.72f, 1.0f }, 0.0f, 0.68f, "White", "AlpineStone_Normal", "White", { 3.0f, 3.0f });
        oakLeaf.subsurfaceStrength = 0.65f;
        oakLeaf.windStrength = 0.28f;
        oakLeaf.doubleSided = true;

        auto& pineLeaf = makeMat("PineNeedles", { 0.76f, 0.88f, 0.78f, 1.0f }, 0.0f, 0.74f, "White", "Bark_Normal", "White", { 4.0f, 4.0f });
        pineLeaf.subsurfaceStrength = 0.42f;
        pineLeaf.windStrength = 0.18f;
        pineLeaf.doubleSided = true;

        auto& terrain = makeMat("TerrainBiome", { 1.0f, 1.0f, 1.0f, 1.0f }, 0.0f, 0.84f, "AlpineStone_Albedo", "AlpineStone_Normal", "White", { 14.0f, 14.0f });
        terrain.isTerrainSplat = true;

        auto& water = makeMat("AlpineWater", { 0.06f, 0.34f, 0.44f, 0.84f }, 0.04f, 0.06f, "White", "Marble_Normal", "White", { 8.0f, 8.0f }, {0,0,0}, 0.0f, 0.95f, 0.04f);
        water.isWater = true;

        makeMat("AetherCyanGlow", { 0.22f, 0.94f, 1.00f, 1.0f }, 0.15f, 0.14f, "White", "FlatNormal", "White", { 1, 1 }, { 0.18f, 0.92f, 1.00f }, 6.8f, 0.8f, 0.08f);
        makeMat("MoltenEmber",    { 1.00f, 0.45f, 0.10f, 1.0f }, 0.05f, 0.35f, "White", "Basalt_Normal", "White", { 2, 2 }, { 1.00f, 0.42f, 0.08f }, 7.5f);
        makeMat("EmissiveCyan",   { 0.15f, 0.88f, 1.00f, 1.0f }, 0.0f,  0.20f, "White", "FlatNormal", "White", { 1, 1 }, { 0.18f, 0.88f, 1.0f }, 5.5f);
        makeMat("EmissiveAmber",  { 1.00f, 0.58f, 0.12f, 1.0f }, 0.0f,  0.20f, "White", "FlatNormal", "White", { 1, 1 }, { 1.00f, 0.48f, 0.10f }, 6.0f);
        makeMat("EmissiveSolar",  { 1.00f, 0.84f, 0.35f, 1.0f }, 0.0f,  0.30f, "White", "FlatNormal", "White", { 1, 1 }, { 1.00f, 0.72f, 0.22f }, 9.0f);

        // Acheron 9.0/10.0 Versatile Materials: Photorealistic Refractive/SSS + Stylized Cel/Painterly/Botanical!
        {
            auto& ice = makeMat("GlacialIceCrystal", { 0.14f, 0.58f, 0.90f, 1.0f }, 0.0f, 0.06f, "White", "FlatNormal", "White", { 1, 1 }, { 0.10f, 0.62f, 0.92f }, 0.16f, 0.90f, 0.05f);
            ice.isRefractive = true;
            ice.shadingModel = ShadingModel::Refractive;

            auto& glass = makeMat("ArchitecturalGlass", { 0.84f, 0.94f, 0.98f, 1.0f }, 0.0f, 0.04f, "White", "FlatNormal", "White", { 1, 1 }, { 0, 0, 0 }, 0.0f, 0.95f, 0.04f);
            glass.isRefractive = true;
            glass.shadingModel = ShadingModel::Refractive;

            auto& skin = makeMat("HeroSkinSSS", { 0.86f, 0.66f, 0.54f, 1.0f }, 0.0f, 0.40f, "White", "FlatNormal", "White", { 1, 1 }, { 0, 0, 0 }, 0.0f, 0.0f, 0.22f);
            skin.subsurfaceStrength = 0.92f;
            skin.shadingModel       = ShadingModel::Subsurface;

            makeMat("CavernDarkStone", { 0.11f, 0.13f, 0.17f, 1.0f }, 0.06f, 0.46f, "Basalt_Albedo", "Basalt_Normal", "White", { 4, 4 }, { 0, 0, 0 }, 0.0f, 0.20f, 0.22f);

            // Stylized Cel / Painterly / Botanical Starter Materials (proving per-material style versatility!)
            auto& stHero = makeMat("StylizedHeroSuit", { 0.048f, 0.044f, 0.058f, 1.0f }, 0.18f, 0.36f, "White", "FlatNormal", "White", { 1, 1 }, { 0.0f, 0.0f, 0.0f }, 0.0f);
            stHero.shadingModel   = ShadingModel::StylizedToon;
            stHero.toonSteps      = 3.0f;
            stHero.toonSmoothness = 0.06f;
            stHero.shadowTint     = { 0.25f, 0.14f, 0.24f };
            stHero.rimColor       = { 1.00f, 0.78f, 0.36f };
            stHero.rimStrength    = 0.34f;
            stHero.outlineWidth   = 1.45f;
            stHero.outlineColor   = { 0.015f, 0.010f, 0.020f };

            auto& sakura = makeMat("SakuraBlossomFoliage", { 0.98f, 0.62f, 0.78f, 1.0f }, 0.0f, 0.56f, "White", "FlatNormal", "White", { 2, 2 });
            sakura.shadingModel        = ShadingModel::Foliage;
            sakura.foliageTranslucency = 1.20f;
            sakura.windStrength        = 0.48f;
            sakura.shadowTint          = { 0.64f, 0.38f, 0.62f };
            sakura.rimColor            = { 1.00f, 0.88f, 0.94f };
            sakura.rimStrength         = 0.45f;
            sakura.doubleSided         = true;

            auto& cliff = makeMat("PainterlyOchreCliff", { 0.82f, 0.68f, 0.42f, 1.0f }, 0.0f, 0.82f, "AlpineStone_Albedo", "AlpineStone_Normal", "White", { 3, 2 });
            cliff.shadingModel   = ShadingModel::StylizedToon;
            cliff.toonSteps      = 4.0f;
            cliff.toonSmoothness = 0.24f;
            cliff.shadowTint     = { 0.42f, 0.44f, 0.32f };
            cliff.rimColor       = { 1.00f, 0.92f, 0.72f };
            cliff.rimStrength    = 0.16f;

            auto& meadow = makeMat("PainterlyEmeraldGrass", { 0.34f, 0.68f, 0.22f, 1.0f }, 0.0f, 0.86f, "White", "FlatNormal", "White", { 4, 4 });
            meadow.shadingModel   = ShadingModel::StylizedToon;
            meadow.toonSteps      = 4.0f;
            meadow.toonSmoothness = 0.32f;
            meadow.shadowTint     = { 0.18f, 0.42f, 0.26f };

            auto& emShrub = makeMat("StylizedEmeraldShrub", { 0.20f, 0.52f, 0.14f, 1.0f }, 0.0f, 0.66f, "White", "FlatNormal", "White", { 2, 2 });
            emShrub.shadingModel        = ShadingModel::Foliage;
            emShrub.foliageTranslucency = 0.82f;
            emShrub.windStrength        = 0.42f;
            emShrub.shadowTint          = { 0.12f, 0.34f, 0.16f };
            emShrub.doubleSided         = true;

            auto& shrub = makeMat("GoldenShrubFoliage", { 0.98f, 0.84f, 0.22f, 1.0f }, 0.0f, 0.55f, "White", "FlatNormal", "White", { 2, 2 });
            shrub.shadingModel        = ShadingModel::Foliage;
            shrub.foliageTranslucency = 1.05f;
            shrub.windStrength        = 0.48f;
            shrub.shadowTint          = { 0.55f, 0.52f, 0.14f };
            shrub.doubleSided         = true;

            auto& vermilion = makeMat("VermilionLanternWood", { 0.78f, 0.20f, 0.15f, 1.0f }, 0.04f, 0.45f, "Bark_Albedo", "Bark_Normal", "White", { 1, 1 });
            vermilion.shadingModel   = ShadingModel::StylizedToon;
            vermilion.toonSteps      = 3.0f;
            vermilion.toonSmoothness = 0.10f;
            vermilion.shadowTint     = { 0.38f, 0.12f, 0.16f };
            vermilion.outlineWidth   = 0.65f;
            vermilion.outlineColor   = { 0.16f, 0.06f, 0.05f };

            auto& steps = makeMat("MossyStoneSteps", { 0.52f, 0.58f, 0.50f, 1.0f }, 0.0f, 0.78f, "AlpineStone_Albedo", "AlpineStone_Normal", "White", { 2, 2 });
            steps.shadingModel   = ShadingModel::StylizedToon;
            steps.toonSteps      = 4.0f;
            steps.toonSmoothness = 0.22f;
            steps.shadowTint     = { 0.26f, 0.36f, 0.36f };

            auto& darkCliff = makeMat("DarkCavernOverhang", { 0.24f, 0.36f, 0.30f, 1.0f }, 0.0f, 0.86f, "AlpineStone_Albedo", "AlpineStone_Normal", "White", { 3, 2 });
            darkCliff.shadingModel   = ShadingModel::StylizedToon;
            darkCliff.toonSteps      = 4.0f;
            darkCliff.toonSmoothness = 0.26f;
            darkCliff.shadowTint     = { 0.12f, 0.24f, 0.22f };

            auto& sakuraBark = makeMat("StylizedWarmBark", { 0.42f, 0.30f, 0.18f, 1.0f }, 0.0f, 0.82f, "Bark_Albedo", "Bark_Normal", "White", { 2, 3 });
            sakuraBark.shadingModel   = ShadingModel::StylizedToon;
            sakuraBark.toonSteps      = 4.0f;
            sakuraBark.toonSmoothness = 0.18f;
            sakuraBark.shadowTint     = { 0.22f, 0.16f, 0.14f };
            sakuraBark.outlineWidth   = 0.45f;
        }
    }

    MeshHandle AssetManager::registerMesh(std::unique_ptr<Mesh> mesh)
    {
        if (!mesh) return {};
        mesh->uploadToGpu(m_device);
        const std::string name = mesh->name();
        if (auto it = m_meshByName.find(name); it != m_meshByName.end())
        {
            m_meshes[it->second.index] = std::move(mesh);
            return it->second;
        }
        const MeshHandle h{ static_cast<u32>(m_meshes.size()), 1 };
        m_meshes.push_back(std::move(mesh));
        m_meshByName[name] = h;
        return h;
    }

    Result<MeshHandle> AssetManager::loadObjMesh(const std::string& filePath)
    {
        auto res = ObjLoader::loadFromFile(filePath);
        if (!res) return std::unexpected(res.error());
        return registerMesh(std::move(*res));
    }

    Result<ObjImportResult> AssetManager::loadObjAsset(const std::string& filePath)
    {
        return ObjLoader::importFile(filePath, *this);
    }

    Result<GltfImportResult> AssetManager::loadGltfAsset(const std::string& filePath)
    {
        return GltfLoader::importFile(filePath, *this);
    }

    MeshHandle AssetManager::findMesh(const std::string& name) const
    {
        auto it = m_meshByName.find(name);
        return it != m_meshByName.end() ? it->second : MeshHandle{};
    }

    Mesh* AssetManager::getMesh(MeshHandle handle)
    {
        return (handle.isValid() && handle.index < m_meshes.size()) ? m_meshes[handle.index].get() : nullptr;
    }

    const Mesh* AssetManager::getMesh(MeshHandle handle) const
    {
        return (handle.isValid() && handle.index < m_meshes.size()) ? m_meshes[handle.index].get() : nullptr;
    }

    std::vector<std::string> AssetManager::listMeshNames() const
    {
        std::vector<std::string> names;
        names.reserve(m_meshes.size());
        for (const auto& m : m_meshes) names.push_back(m->name());
        return names;
    }

    TextureHandle AssetManager::registerTexture(const std::string& name, rhi::GpuTexture tex)
    {
        if (auto it = m_texByName.find(name); it != m_texByName.end())
        {
            m_textures[it->second.index] = std::move(tex);
            return it->second;
        }
        const TextureHandle h{ static_cast<u32>(m_textures.size()), 1 };
        m_textures.push_back(std::move(tex));
        m_textureNames.push_back(name);
        m_texByName[name] = h;
        return h;
    }

    Result<TextureHandle> AssetManager::loadTextureFromFile(const std::string& filePath, bool srgb)
    {
        auto res = rhi::GpuTexture::loadFromFileWIC(m_device, filePath, srgb);
        if (!res) return std::unexpected(res.error());
        const std::string stem = std::filesystem::path(filePath).stem().string();
        return registerTexture(stem.empty() ? filePath : stem, std::move(*res));
    }

    Result<TextureHandle> AssetManager::loadTextureFromMemory(const std::string& name, const u8* bytes, usize byteCount, bool srgb)
    {
        const std::wstring wName(name.begin(), name.end());
        auto res = rhi::GpuTexture::loadFromMemoryWIC(m_device, bytes, byteCount, srgb, wName);
        if (!res) return std::unexpected(res.error());
        return registerTexture(name, std::move(*res));
    }

    TextureHandle AssetManager::createTextureFromRGBA8(
        const std::string& name, u32 width, u32 height, const u8* rgba8Pixels, bool srgb)
    {
        const std::wstring wName(name.begin(), name.end());
        auto tex = rhi::GpuTexture::createTexture2D(m_device, width, height, rgba8Pixels, srgb, true, wName);
        return registerTexture(name, std::move(tex));
    }

    TextureHandle AssetManager::findTexture(const std::string& name) const
    {
        auto it = m_texByName.find(name);
        return it != m_texByName.end() ? it->second : TextureHandle{};
    }

    const rhi::GpuTexture* AssetManager::getTexture(TextureHandle handle) const
    {
        return (handle.isValid() && handle.index < m_textures.size()) ? &m_textures[handle.index] : nullptr;
    }

    u32 AssetManager::bindlessIndexOf(TextureHandle handle, u32 fallbackIndex) const
    {
        if (const auto* t = getTexture(handle); t && t->bindlessIndex() != kInvalidIndex)
            return t->bindlessIndex();
        return fallbackIndex;
    }

    std::vector<std::string> AssetManager::listTextureNames() const
    {
        return m_textureNames;
    }

    MaterialHandle AssetManager::createMaterial(Material mat)
    {
        if (!mat.albedoTexture.isValid()) mat.albedoTexture = m_whiteTex;
        if (!mat.normalTexture.isValid()) mat.normalTexture = m_flatNormalTex;
        if (!mat.metallicRoughnessTexture.isValid()) mat.metallicRoughnessTexture = m_whiteTex;

        if (auto it = m_matByName.find(mat.name); it != m_matByName.end())
        {
            m_materials[it->second.index] = std::move(mat);
            return it->second;
        }
        const MaterialHandle h{ static_cast<u32>(m_materials.size()), 1 };
        m_matByName[mat.name] = h;
        m_materials.push_back(std::move(mat));
        return h;
    }

    MaterialHandle AssetManager::cloneMaterial(MaterialHandle src, const std::string& newName)
    {
        Material copy = (src.isValid() && src.index < m_materials.size()) ? m_materials[src.index] : Material{};
        copy.name = newName;
        return createMaterial(std::move(copy));
    }

    MaterialHandle AssetManager::findMaterial(const std::string& name) const
    {
        auto it = m_matByName.find(name);
        return it != m_matByName.end() ? it->second : MaterialHandle{};
    }

    Material* AssetManager::getMaterial(MaterialHandle handle)
    {
        return (handle.isValid() && handle.index < m_materials.size()) ? &m_materials[handle.index] : nullptr;
    }

    const Material* AssetManager::getMaterial(MaterialHandle handle) const
    {
        return (handle.isValid() && handle.index < m_materials.size()) ? &m_materials[handle.index] : nullptr;
    }

    std::vector<std::string> AssetManager::listMaterialNames() const
    {
        std::vector<std::string> out;
        out.reserve(m_materials.size());
        for (const auto& m : m_materials) out.push_back(m.name);
        return out;
    }

    SkeletonHandle AssetManager::registerSkeleton(std::unique_ptr<Skeleton> skeleton)
    {
        if (!skeleton) return {};
        const std::string name = skeleton->name;
        const SkeletonHandle h{ static_cast<u32>(m_skeletons.size()), 1 };
        m_skeletons.push_back(std::move(skeleton));
        m_skelByName[name] = h;
        return h;
    }

    SkeletonHandle AssetManager::findSkeleton(const std::string& name) const
    {
        auto it = m_skelByName.find(name);
        return it != m_skelByName.end() ? it->second : SkeletonHandle{};
    }

    const Skeleton* AssetManager::getSkeleton(SkeletonHandle handle) const
    {
        return (handle.isValid() && handle.index < m_skeletons.size()) ? m_skeletons[handle.index].get() : nullptr;
    }

    std::vector<std::string> AssetManager::listSkeletonNames() const
    {
        std::vector<std::string> out;
        out.reserve(m_skeletons.size());
        for (const auto& s : m_skeletons) out.push_back(s->name);
        return out;
    }

    AnimationClipHandle AssetManager::registerAnimationClip(std::unique_ptr<AnimationClip> clip)
    {
        if (!clip) return {};
        const std::string name = clip->name;
        const AnimationClipHandle h{ static_cast<u32>(m_clips.size()), 1 };
        m_clips.push_back(std::move(clip));
        m_clipByName[name] = h;
        return h;
    }

    AnimationClipHandle AssetManager::findAnimationClip(const std::string& name) const
    {
        auto it = m_clipByName.find(name);
        return it != m_clipByName.end() ? it->second : AnimationClipHandle{};
    }

    const AnimationClip* AssetManager::getAnimationClip(AnimationClipHandle handle) const
    {
        return (handle.isValid() && handle.index < m_clips.size()) ? m_clips[handle.index].get() : nullptr;
    }

    std::vector<std::string> AssetManager::listAnimationClipNames() const
    {
        std::vector<std::string> out;
        out.reserve(m_clips.size());
        for (const auto& c : m_clips) out.push_back(c->name);
        return out;
    }
}
