#include <Acheron/World/Terrain.h>
#include <Acheron/World/LargeTerrain.h>
#include <Acheron/Content/TerrainTiles.h>
#include <Acheron/Gfx/UploadManager.h>
#include <Acheron/Core/Logger.h>
#include <algorithm>
#include <bit>
#include <cmath>
#include <format>
#include <utility>

namespace acheron::world
{
    using namespace content;

    namespace
    {
        u32 hashU32(u32 x)
        {
            x ^= x >> 16; x *= 0x7FEB352Du;
            x ^= x >> 15; x *= 0x846CA68Bu;
            x ^= x >> 16;
            return x;
        }

        f32 hash2D(i32 x, i32 z, u32 seed)
        {
            const u32 h = hashU32(static_cast<u32>(x) * 0x8DA6B343u ^ static_cast<u32>(z) * 0xD8163841u ^ seed);
            return static_cast<f32>(h & 0xFFFFFFu) / 16777215.0f;
        }

        f32 valueNoise2D(f32 x, f32 z, u32 seed)
        {
            const f32 fx = std::floor(x), fz = std::floor(z);
            const i32 xi = static_cast<i32>(fx), zi = static_cast<i32>(fz);
            f32 tx = x - fx, tz = z - fz;
            tx = tx * tx * (3.0f - 2.0f * tx);
            tz = tz * tz * (3.0f - 2.0f * tz);
            const f32 a = hash2D(xi, zi, seed), b = hash2D(xi + 1, zi, seed);
            const f32 c = hash2D(xi, zi + 1, seed), d = hash2D(xi + 1, zi + 1, seed);
            return (a + (b - a) * tx) + ((c + (d - c) * tx) - (a + (b - a) * tx)) * tz;
        }

        f32 fbmHeight(f32 x, f32 z, f32 freq, u32 seed)
        {
            f32 sum = 0.0f, amp = 0.52f, f = freq;
            for (u32 o = 0; o < 5; ++o)
            {
                const f32 n = valueNoise2D(x * f, z * f, seed + o * 101u);
                // Mild ridged mountain blend on higher octaves
                const f32 ridge = 1.0f - std::abs(n * 2.0f - 1.0f);
                sum += (o >= 2 ? (n * 0.6f + ridge * 0.4f) : n) * amp;
                f *= 2.03f;
                amp *= 0.48f;
            }
            return sum;
        }

        u64 configHash(const TerrainComponent& tc)
        {
            u64 h = gfx::hashCombine(tc.resolution, tc.chunksPerSide);
            h = gfx::hashCombine(h, tc.seed);
            u32 bits[3]{};
            std::memcpy(&bits[0], &tc.worldSize, 4);
            std::memcpy(&bits[1], &tc.maxHeight, 4);
            std::memcpy(&bits[2], &tc.noiseFrequency, 4);
            for (u32 b : bits) h = gfx::hashCombine(h, b);
            return h;
        }

        void computeAutoSplat(TerrainComponent& tc)
        {
            const u32 res = tc.resolution;
            const f32 cell = tc.worldSize / static_cast<f32>(res - 1);
            tc.splatRgba.resize(static_cast<usize>(res) * res * 4);
            for (u32 z = 0; z < res; ++z)
            {
                for (u32 x = 0; x < res; ++x)
                {
                    const f32 h = tc.heights[z * res + x];
                    const f32 hL = tc.heights[z * res + (x > 0 ? x - 1 : x)];
                    const f32 hR = tc.heights[z * res + (x + 1 < res ? x + 1 : x)];
                    const f32 hD = tc.heights[(z > 0 ? z - 1 : z) * res + x];
                    const f32 hU = tc.heights[(z + 1 < res ? z + 1 : z) * res + x];
                    const Vec3 n = Vec3(hL - hR, 2.0f * cell, hD - hU).normalized();
                    const f32 slope = 1.0f - std::clamp(n.y, 0.0f, 1.0f);
                    const f32 normH = tc.maxHeight > 1e-4f ? std::clamp(h / tc.maxHeight, 0.0f, 1.0f) : 0.0f;

                    f32 rock  = std::clamp((slope - 0.14f) * 4.5f, 0.0f, 1.0f);
                    f32 snow  = std::clamp((normH - 0.68f) * 4.2f, 0.0f, 1.0f) * (1.0f - rock * 0.7f);
                    f32 dirt  = std::clamp((0.28f - normH) * 3.5f, 0.0f, 1.0f) * (1.0f - rock);
                    f32 grass = (std::max)(0.0f, 1.0f - rock - snow - dirt);
                    const f32 sum = (std::max)(grass + rock + dirt + snow, 1e-5f);
                    u8* p = &tc.splatRgba[(static_cast<usize>(z) * res + x) * 4];
                    p[0] = static_cast<u8>(std::clamp(grass / sum, 0.0f, 1.0f) * 255.0f + 0.5f);
                    p[1] = static_cast<u8>(std::clamp(rock  / sum, 0.0f, 1.0f) * 255.0f + 0.5f);
                    p[2] = static_cast<u8>(std::clamp(dirt  / sum, 0.0f, 1.0f) * 255.0f + 0.5f);
                    p[3] = static_cast<u8>(std::clamp(snow  / sum, 0.0f, 1.0f) * 255.0f + 0.5f);
                }
            }
        }

        MeshData buildChunkMesh(const TerrainComponent& tc, u32 cx, u32 cz)
        {
            const u32 res = tc.resolution;
            const u32 chunks = tc.chunksPerSide;
            const u32 x0 = (cx * (res - 1)) / chunks;
            const u32 x1 = ((cx + 1) * (res - 1)) / chunks;
            const u32 z0 = (cz * (res - 1)) / chunks;
            const u32 z1 = ((cz + 1) * (res - 1)) / chunks;
            const u32 w = x1 - x0 + 1;
            const u32 h = z1 - z0 + 1;

            const f32 half = tc.worldSize * 0.5f;
            const f32 cell = tc.worldSize / static_cast<f32>(res - 1);

            MeshData md{};
            md.vertices.reserve(static_cast<usize>(w) * h);
            md.indices.reserve(static_cast<usize>(w - 1) * (h - 1) * 6);

            for (u32 gz = z0; gz <= z1; ++gz)
            {
                for (u32 gx = x0; gx <= x1; ++gx)
                {
                    const f32 u = static_cast<f32>(gx) / static_cast<f32>(res - 1);
                    const f32 v = static_cast<f32>(gz) / static_cast<f32>(res - 1);
                    const f32 y = tc.heights[gz * res + gx];
                    const f32 hL = tc.heights[gz * res + (gx > 0 ? gx - 1 : gx)];
                    const f32 hR = tc.heights[gz * res + (gx + 1 < res ? gx + 1 : gx)];
                    const f32 hD = tc.heights[(gz > 0 ? gz - 1 : gz) * res + gx];
                    const f32 hU = tc.heights[(gz + 1 < res ? gz + 1 : gz) * res + gx];
                    const Vec3 n = Vec3(hL - hR, 2.0f * cell, hD - hU).normalized();

                    Vertex vx{};
                    vx.position = { u * tc.worldSize - half, y, v * tc.worldSize - half };
                    vx.normal   = n;
                    vx.uv       = { u, v };
                    md.vertices.push_back(vx);
                }
            }

            for (u32 lz = 0; lz + 1 < h; ++lz)
            {
                for (u32 lx = 0; lx + 1 < w; ++lx)
                {
                    const u32 a = lz * w + lx;
                    const u32 b = a + w;
                    // Clockwise winding in LH (+X right, +Z forward, +Y up)
                    md.indices.insert(md.indices.end(), { a, b, a + 1, a + 1, b, b + 1 });
                }
            }
            fixWindingToNormals(md);
            computeTangents(md);
            return md;
        }

        void uploadSplatTexture(TerrainComponent& tc, AssetDatabase& assets, gfx::GfxDevice& device, u64 entityUuid)
        {
            const std::string texPath = std::format("generated://terrain/{:016x}/splat", entityUuid);
            const u64 texId = AssetDatabase::idFromPath(texPath);
            const TextureAsset* existing = assets.texture(texId);
            if (!existing || !existing->texture.isValid() || existing->width != tc.resolution)
            {
                // Uncompressed linear RGBA8 texture so real-time brush painting uploads instantaneously.
                tc.splatTextureId = assets.addTexture(texPath, "Terrain Splat", tc.splatRgba.data(), tc.resolution, tc.resolution, false);
                return;
            }
            gfx::SubresourceData sub{};
            sub.data       = tc.splatRgba.data();
            sub.rowPitch   = static_cast<u64>(tc.resolution) * 4;
            sub.slicePitch = sub.rowPitch * tc.resolution;
            device.uploads().uploadTexture(existing->texture, { &sub, 1 });
        }

        // ---- T10.7: megatexture ------------------------------------------------------------
        // Bakes what the terrain shader blends live (the same four layers and weights) with finer relief, in linear
        // colour, plus the relief itself for the normal map. Lengths in metres of terrain space.
        class GroundBaker
        {
        public:
            explicit GroundBaker(const TerrainComponent& tc) : m_tc(tc) {}

            // u, v in [0, 1]. Returns the relief in metres.
            f32 sample(f32 u, f32 v, Vec3* color) const
            {
                const u32 res = m_tc.resolution;
                const f32 gx = std::clamp(u, 0.0f, 1.0f) * static_cast<f32>(res - 1), gz = std::clamp(v, 0.0f, 1.0f) * static_cast<f32>(res - 1);
                const u32 x0 = (std::min)(static_cast<u32>(gx), res - 2), z0 = (std::min)(static_cast<u32>(gz), res - 2);
                const f32 tx = gx - static_cast<f32>(x0), tz = gz - static_cast<f32>(z0);
                const usize i = static_cast<usize>(z0) * res + x0;
                const f32 h00 = m_tc.heights[i], h10 = m_tc.heights[i + 1], h01 = m_tc.heights[i + res], h11 = m_tc.heights[i + res + 1];
                const f32 y = (h00 + (h10 - h00) * tx) * (1.0f - tz) + (h01 + (h11 - h01) * tx) * tz;
                const f32 cell = m_tc.worldSize / static_cast<f32>(res - 1);
                const f32 sx = ((h10 - h00) * (1.0f - tz) + (h11 - h01) * tz) / cell, sz = ((h01 - h00) * (1.0f - tx) + (h11 - h10) * tx) / cell;
                const f32 up = 1.0f / std::sqrt(1.0f + sx * sx + sz * sz);

                f32 w[4];
                const f32 a = (1.0f - tx) * (1.0f - tz), b = tx * (1.0f - tz), c = (1.0f - tx) * tz, d = tx * tz;
                const u8* s = m_tc.splatRgba.data() + i * 4;
                const usize row = static_cast<usize>(res) * 4;
                for (u32 k = 0; k < 4; ++k) w[k] = (s[k] * a + s[4 + k] * b + s[row + k] * c + s[row + 4 + k] * d) / 255.0f;
                const f32 cliff = std::clamp((0.86f - up) * 5.0f, 0.0f, 1.0f) * 0.75f;
                for (u32 k = 0; k < 4; ++k) w[k] *= 1.0f - cliff;
                w[1] += cliff;

                const f32 x = u * m_tc.worldSize, z = v * m_tc.worldSize;
                const u32 seed = m_tc.seed;
                const f32 broad = valueNoise2D(x * 0.045f, z * 0.045f, seed + 11), mid = valueNoise2D(x * 0.37f, z * 0.37f, seed + 12);
                const f32 fine = valueNoise2D(x * 1.9f, z * 1.9f, seed + 13), grain = valueNoise2D(x * 5.3f, z * 5.3f, seed + 14);
                const f32 strata = 0.5f + 0.5f * std::sin(y * 1.9f + broad * 11.0f + mid * 4.0f);
                const f32 crack = 1.0f - std::abs(2.0f * valueNoise2D(x * 0.55f + mid * 2.5f, z * 0.55f + fine * 0.6f + broad * 3.0f, seed + 15) - 1.0f);  // ridges
                const f32 pebble = std::clamp((grain - 0.55f) * 4.0f, 0.0f, 1.0f);
                const f32 h[4] = { 0.25f + 0.25f * fine + 0.15f * grain, 0.2f + 0.45f * strata * (0.5f + 0.5f * fine) + 0.3f * (1.0f - crack * crack), 0.15f + 0.2f * mid + 0.35f * pebble, 0.45f + 0.1f * mid };

                f32 top = 0.0f, r[4], sum = 0.0f, relief = 0.0f;
                for (u32 k = 0; k < 4; ++k) top = (std::max)(top, w[k] > 0.004f ? w[k] + h[k] : 0.0f);
                for (u32 k = 0; k < 4; ++k) sum += r[k] = (std::max)(w[k] + h[k] - (top - 0.15f), 0.0f) * std::clamp(w[k] * 16.0f, 0.0f, 1.0f);
                sum = (std::max)(sum, 1e-4f);
                constexpr f32 kRelief[4] = { 0.10f, 0.55f, 0.12f, 0.10f };
                for (u32 k = 0; k < 4; ++k) relief += (r[k] /= sum) * h[k] * kRelief[k];
                if (color)
                {
                    const Vec3 grass = (Vec3{ 0.14f, 0.34f, 0.08f } * (1.0f - broad) + Vec3{ 0.31f, 0.38f, 0.12f } * broad) * (0.55f + 0.5f * fine + 0.25f * grain);
                    const Vec3 rock  = (Vec3{ 0.30f, 0.28f, 0.26f } * (1.0f - strata) + Vec3{ 0.46f, 0.41f, 0.34f } * strata) * (1.05f - 0.6f * crack * crack * crack) * (0.8f + 0.3f * grain);
                    const Vec3 dirt  = Vec3{ 0.34f, 0.23f, 0.14f } * (0.6f + 0.35f * mid + 0.2f * fine) * (1.0f - pebble) + Vec3{ 0.42f, 0.37f, 0.31f } * pebble;
                    const Vec3 snow  = Vec3{ 0.86f, 0.90f, 0.96f } * (0.93f + 0.07f * mid);
                    *color = grass * r[0] + rock * r[1] + dirt * r[2] + snow * r[3];
                }
                return relief;
            }

        private:
            const TerrainComponent& m_tc;
        };

        // Puts the megatexture (baked now if asked to, else only from the cache) or the live layer blend on the terrain.
        void applyMegatexture(TerrainComponent& tc, AssetDatabase& assets)
        {
            const bool bake = std::exchange(tc.bakeMegatexture, false);
            tc.megatextureApplied = static_cast<i32>(tc.megatexture);
            tc.megatextureReady = false;
            MaterialAsset* ma = assets.material(tc.terrainMaterialId);
            if (!ma) return;
            u64 color = 0, normal = 0;
            if (tc.megatexture != TerrainMegatexture::Off)
            {
                const u32 size = tc.megatexture == TerrainMegatexture::Size16K ? 16384u : 8192u;
                constexpr u64 kVersion = 2;  // of GroundBaker
                u64 h = hashBytes(tc.heights.data(), tc.heights.size() * sizeof(f32), kVersion);
                h = hashBytes(tc.splatRgba.data(), tc.splatRgba.size(), h);
                h = gfx::hashCombine(gfx::hashCombine(h, std::bit_cast<u32>(tc.worldSize)), (static_cast<u64>(tc.seed) << 32) | size);
                const GroundBaker ground(tc);
                static const std::vector<u8> srgb = [] {
                    std::vector<u8> t(4097);
                    for (u32 i = 0; i <= 4096; ++i)
                    {
                        const f32 v = static_cast<f32>(i) / 4096.0f;
                        t[i] = static_cast<u8>((v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f) * 255.0f + 0.5f);
                    }
                    return t;
                }();
                color = assets.addTextureRows(std::format("generated://terrain/mega/{:016x}/color", h), "Terrain Megatexture", TextureKind::Color, h, size, size,
                    [&](u32 y0, u32 y1, u8* out) {
                        const f32 inv = 1.0f / static_cast<f32>(size);
                        for (u32 y = y0; y < y1; ++y)
                            for (u32 x = 0; x < size; ++x, out += 4)
                            {
                                Vec3 c;
                                ground.sample((static_cast<f32>(x) + 0.5f) * inv, (static_cast<f32>(y) + 0.5f) * inv, &c);
                                out[0] = srgb[static_cast<u32>(std::clamp(c.x, 0.0f, 1.0f) * 4096.0f)];
                                out[1] = srgb[static_cast<u32>(std::clamp(c.y, 0.0f, 1.0f) * 4096.0f)];
                                out[2] = srgb[static_cast<u32>(std::clamp(c.z, 0.0f, 1.0f) * 4096.0f)];
                                out[3] = 255;
                            }
                    }, bake);
                const u32 half = size / 2;
                if (color) normal = assets.addTextureRows(std::format("generated://terrain/mega/{:016x}/normal", h), "Terrain Megatexture Normals",
                    TextureKind::Normal, h, half, half, [&](u32 y0, u32 y1, u8* out) {
                        const f32 inv = 1.0f / static_cast<f32>(half), texels = static_cast<f32>(half) / tc.worldSize * 0.5f;
                        std::vector<f32> rows[3];  // relief above, at and below the current row, one texel more on both sides
                        const auto fill = [&](std::vector<f32>& r, i32 y) {
                            r.resize(half + 2);
                            for (u32 x = 0; x < half + 2; ++x) r[x] = ground.sample((static_cast<f32>(x) - 0.5f) * inv, (static_cast<f32>(y) + 0.5f) * inv, nullptr);
                        };
                        fill(rows[0], static_cast<i32>(y0) - 1);
                        fill(rows[1], static_cast<i32>(y0));
                        for (u32 y = y0; y < y1; ++y)
                        {
                            fill(rows[2], static_cast<i32>(y) + 1);
                            for (u32 x = 0; x < half; ++x, out += 4)
                            {
                                const Vec3 n = Vec3((rows[1][x] - rows[1][x + 2]) * texels, (rows[0][x + 1] - rows[2][x + 1]) * texels, 1.0f).normalized();
                                out[0] = static_cast<u8>((n.x * 0.5f + 0.5f) * 255.0f + 0.5f);
                                out[1] = static_cast<u8>((n.y * 0.5f + 0.5f) * 255.0f + 0.5f);
                                out[2] = static_cast<u8>((n.z * 0.5f + 0.5f) * 255.0f + 0.5f);
                                out[3] = 255;
                            }
                            std::swap(rows[0], rows[1]);
                            std::swap(rows[1], rows[2]);
                        }
                    }, bake);
                if (!normal) ACH_LOG_WARN("Terrain", "The terrain's megatexture is not baked: showing the live layers (Inspector > Bake Megatexture).");
            }
            tc.megatextureReady = normal != 0;
            ma->baseColorTexture.id = normal ? color : tc.splatTextureId;
            ma->normalTexture.id    = normal;
            ma->flags               = normal ? 0u : 1u;
        }

        void ensureTerrainResources(TerrainComponent& tc, AssetDatabase& assets, gfx::GfxDevice& device, u64 entityUuid)
        {
            tc.resolution    = std::clamp(tc.resolution, 17u, 257u);
            tc.chunksPerSide = std::clamp(tc.chunksPerSide, 1u, 8u);
            tc.worldSize     = std::clamp(tc.worldSize, 8.0f, 2000.0f);
            tc.maxHeight     = std::clamp(tc.maxHeight, 0.5f, 400.0f);

            const u64 h = configHash(tc);
            const bool regenHeights = tc.heights.size() != static_cast<usize>(tc.resolution) * tc.resolution || tc.generatedHash != h;
            if (regenHeights)
            {
                tc.heights.resize(static_cast<usize>(tc.resolution) * tc.resolution);
                const f32 half = tc.worldSize * 0.5f;
                for (u32 z = 0; z < tc.resolution; ++z)
                {
                    for (u32 x = 0; x < tc.resolution; ++x)
                    {
                        const f32 wx = (static_cast<f32>(x) / (tc.resolution - 1)) * tc.worldSize - half;
                        const f32 wz = (static_cast<f32>(z) / (tc.resolution - 1)) * tc.worldSize - half;
                        const f32 radial = std::sqrt(wx * wx + wz * wz) / (half * 0.95f);
                        // Gentle basin near center + rolling ridges around the perimeter
                        const f32 ridge = fbmHeight(wx + 123.4f, wz + 567.8f, tc.noiseFrequency, tc.seed);
                        const f32 flattenCenter = std::clamp((radial - 0.12f) * 1.4f, 0.15f, 1.0f);
                        tc.heights[z * tc.resolution + x] = ridge * tc.maxHeight * flattenCenter;
                    }
                }
                computeAutoSplat(tc);
                tc.generatedHash = h;
            }
            if (tc.splatRgba.size() != static_cast<usize>(tc.resolution) * tc.resolution * 4) computeAutoSplat(tc);

            // Splat texture (stored as linear data; bit0 in Material::flags activates terrain multi-layer PBR shading)
            const std::string texPath = std::format("generated://terrain/{:016x}/splat_{}", entityUuid, tc.generatedHash);
            tc.splatTextureId = assets.addTexture(texPath, "Terrain Splat", tc.splatRgba.data(), tc.resolution, tc.resolution,
                                                  TextureKind::Linear, hashBytes(tc.splatRgba.data(), tc.splatRgba.size()));

            const std::string matPath = std::format("project://materials/Terrain_{:016x}", entityUuid);
            if (!assets.material(AssetDatabase::idFromPath(matPath)))
            {
                MaterialAsset ma{};
                ma.name                 = "Terrain PBR Splat";
                ma.baseColor            = { 1.0f, 1.0f, 1.0f };
                ma.roughness            = tc.roughness;
                ma.metallic             = 0.0f;
                ma.baseColorTexture.id  = tc.splatTextureId;
                ma.flags                = 1u;  // TerrainSplat shader mode
                tc.terrainMaterialId = assets.addMaterial(matPath, std::move(ma));
            }
            else
            {
                tc.terrainMaterialId = AssetDatabase::idFromPath(matPath);
                if (MaterialAsset* ma = assets.material(tc.terrainMaterialId))
                {
                    ma->baseColorTexture.id = tc.splatTextureId;
                    ma->roughness           = tc.roughness;
                    ma->flags               = 1u;
                }
            }

            const u32 totalChunks = tc.chunksPerSide * tc.chunksPerSide;
            tc.chunkMeshIds.resize(totalChunks, 0);
            for (u32 cz = 0; cz < tc.chunksPerSide; ++cz)
            {
                for (u32 cx = 0; cx < tc.chunksPerSide; ++cx)
                {
                    const u32 ci = cz * tc.chunksPerSide + cx;
                    const std::string path = std::format("generated://terrain/{:016x}/chunk_{}_{}", entityUuid, cx, cz);
                    MeshData md = buildChunkMesh(tc, cx, cz);
                    const u64 existingId = AssetDatabase::idFromPath(path);
                    if (assets.mesh(existingId))
                    {
                        assets.updateMesh(existingId, std::move(md), false);
                        tc.chunkMeshIds[ci] = existingId;
                    }
                    else
                    {
                        tc.chunkMeshIds[ci] = assets.addMesh(path, std::format("Terrain Chunk {},{}", cx, cz), std::move(md), false);
                    }
                }
            }
            tc.dirty = false;
            tc.megatextureApplied = -1;
            (void)device;
        }
    }

    void updateSceneTerrains(Scene& scene, AssetDatabase& assets, gfx::GfxDevice& device)
    {
        scene.registry().each<TerrainComponent>([&](ecs::EntityId e, TerrainComponent& tc) {
            if (tc.dirty || tc.chunkMeshIds.empty() || tc.generatedHash != configHash(tc))
            {
                ensureTerrainResources(tc, assets, device, scene.uuid(e));
            }
            if (tc.megatextureApplied != static_cast<i32>(tc.megatexture) || tc.bakeMegatexture) applyMegatexture(tc, assets);
        });
    }

    f32 sampleTerrainHeight(const TerrainComponent& tc, const Mat4& world, f32 wx, f32 wz)
    {
        if (tc.heights.size() != static_cast<usize>(tc.resolution) * tc.resolution || tc.resolution < 2) return 0.0f;
        const Vec3 origin = world.getTranslation();
        const f32 half = tc.worldSize * 0.5f;
        const f32 u = std::clamp((wx - origin.x + half) / tc.worldSize, 0.0f, 1.0f);
        const f32 v = std::clamp((wz - origin.z + half) / tc.worldSize, 0.0f, 1.0f);
        const f32 fx = u * static_cast<f32>(tc.resolution - 1);
        const f32 fz = v * static_cast<f32>(tc.resolution - 1);
        const u32 x0 = (std::min)(static_cast<u32>(fx), tc.resolution - 2);
        const u32 z0 = (std::min)(static_cast<u32>(fz), tc.resolution - 2);
        const f32 tx = fx - x0, tz = fz - z0;
        const f32 h00 = tc.heights[z0 * tc.resolution + x0];
        const f32 h10 = tc.heights[z0 * tc.resolution + x0 + 1];
        const f32 h01 = tc.heights[(z0 + 1) * tc.resolution + x0];
        const f32 h11 = tc.heights[(z0 + 1) * tc.resolution + x0 + 1];
        const f32 hx0 = h00 + (h10 - h00) * tx;
        const f32 hx1 = h01 + (h11 - h01) * tx;
        return origin.y + hx0 + (hx1 - hx0) * tz;
    }

    Vec3 sampleTerrainNormal(const TerrainComponent& tc, const Mat4& world, f32 wx, f32 wz)
    {
        const f32 eps = (std::max)(tc.worldSize / static_cast<f32>((std::max)(tc.resolution, 2u) - 1), 0.1f);
        const f32 hL = sampleTerrainHeight(tc, world, wx - eps, wz);
        const f32 hR = sampleTerrainHeight(tc, world, wx + eps, wz);
        const f32 hD = sampleTerrainHeight(tc, world, wx, wz - eps);
        const f32 hU = sampleTerrainHeight(tc, world, wx, wz + eps);
        return Vec3(hL - hR, 2.0f * eps, hD - hU).normalized();
    }

    bool sampleSceneTerrain(const Scene& scene, f64 wx, f64 wz, f32& outHeight, Vec3& outNormal)
    {
        bool found = false;
        scene.registry().each<TerrainComponent, TransformComponent>([&](ecs::EntityId, const TerrainComponent& tc, const TransformComponent& tr) {
            if (found || tc.heights.empty()) return;
            // T10.1: sample in the terrain's own xz frame (offsets in double), so it stays exact far from the origin
            const f32 lx = static_cast<f32>(wx - tr.worldPosition.x), lz = static_cast<f32>(wz - tr.worldPosition.z);
            const f32 half = tc.worldSize * 0.5f;
            if (lx >= -half && lx <= half && lz >= -half && lz <= half)
            {
                const Mat4 local = tr.world.withTranslation({ 0.0f, static_cast<f32>(tr.worldPosition.y), 0.0f });
                outHeight = sampleTerrainHeight(tc, local, lx, lz);
                outNormal = sampleTerrainNormal(tc, local, lx, lz);
                found = true;
            }
        });
        if (!found)
            scene.registry().each<LargeTerrainComponent, TransformComponent>([&](ecs::EntityId, const LargeTerrainComponent& tc, const TransformComponent& tr) {
                if (!found) found = sampleLargeTerrain(tc, tr, wx, wz, outHeight, outNormal);
            });
        return found;
    }

    bool groundFor(const Scene& scene, const DVec3& feet, f32& outHeight, Vec3& outNormal)
    {
        if (!sampleSceneTerrain(scene, feet.x, feet.z, outHeight, outNormal)) return false;
        bool open = false;
        scene.registry().each<LargeTerrainComponent, TransformComponent>([&](ecs::EntityId, const LargeTerrainComponent& tc, const TransformComponent& tr) {
            if (open || !tc.store || !tc.store->anyHoles()) return;
            const DVec3 c = largeTerrainCorner(tc, tr);
            open = feet.y < static_cast<f64>(outHeight) - kUnderLand || tc.store->hole(feet.x - c.x, feet.z - c.z);
        });
        if (open) { outHeight = kNoGround; outNormal = { 0, 1, 0 }; }
        return true;
    }

    bool raycastTerrain(const TerrainComponent& tc, const Mat4& world, const Vec3& origin, const Vec3& dir, Vec3& outHit)
    {
        if (tc.heights.empty()) return false;
        const Vec3 tOrg = world.getTranslation();
        const f32 half = tc.worldSize * 0.5f;
        const f32 step = (std::max)(tc.worldSize / static_cast<f32>(tc.resolution) * 0.75f, 0.25f);
        f32 prevT = 0.0f;
        bool prevAbove = true;
        for (f32 t = step; t < 400.0f; t += step)
        {
            const Vec3 p = origin + dir * t;
            if (p.x < tOrg.x - half || p.x > tOrg.x + half || p.z < tOrg.z - half || p.z > tOrg.z + half)
            {
                prevT = t;
                continue;
            }
            const f32 h = sampleTerrainHeight(tc, world, p.x, p.z);
            const bool above = p.y >= h;
            if (!above && prevAbove)
            {
                // Binary search refinement
                f32 lo = prevT, hi = t;
                for (int k = 0; k < 8; ++k)
                {
                    const f32 mid = 0.5f * (lo + hi);
                    const Vec3 pm = origin + dir * mid;
                    if (pm.y >= sampleTerrainHeight(tc, world, pm.x, pm.z)) lo = mid;
                    else hi = mid;
                }
                outHit = origin + dir * (0.5f * (lo + hi));
                outHit.y = sampleTerrainHeight(tc, world, outHit.x, outHit.z);
                return true;
            }
            prevAbove = above;
            prevT = t;
        }
        return false;
    }

    void applyTerrainBrush(TerrainComponent& tc, const Mat4& world, const Vec3& hitWorld, f32 dt,
                           AssetDatabase& assets, gfx::GfxDevice& device)
    {
        if (tc.heights.size() != static_cast<usize>(tc.resolution) * tc.resolution) return;
        const u32 res = tc.resolution;
        const Vec3 org = world.getTranslation();
        const f32 half = tc.worldSize * 0.5f;
        const f32 r = (std::max)(tc.brushRadius, 0.5f);
        const f32 str = tc.brushStrength * dt;
        const f32 targetFlat = hitWorld.y - org.y;

        if (tc.brushMode > TerrainBrushMode::PaintSnow) return;  // holes: large terrains only
        const bool isPaint = tc.brushMode >= TerrainBrushMode::PaintGrass;
        u32 minGx = res, maxGx = 0, minGz = res, maxGz = 0;

        for (u32 gz = 0; gz < res; ++gz)
        {
            const f32 wz = org.z + (static_cast<f32>(gz) / (res - 1)) * tc.worldSize - half;
            if (std::abs(wz - hitWorld.z) > r) continue;
            for (u32 gx = 0; gx < res; ++gx)
            {
                const f32 wx = org.x + (static_cast<f32>(gx) / (res - 1)) * tc.worldSize - half;
                const f32 dx = wx - hitWorld.x, dz = wz - hitWorld.z;
                const f32 d = std::sqrt(dx * dx + dz * dz);
                if (d >= r) continue;
                const f32 falloff = 1.0f - d / r;
                const f32 w = falloff * falloff * (3.0f - 2.0f * falloff);
                minGx = (std::min)(minGx, gx); maxGx = (std::max)(maxGx, gx);
                minGz = (std::min)(minGz, gz); maxGz = (std::max)(maxGz, gz);

                const usize idx = static_cast<usize>(gz) * res + gx;
                if (isPaint)
                {
                    const u32 ch = static_cast<u32>(tc.brushMode) - static_cast<u32>(TerrainBrushMode::PaintGrass);
                    u8* px = &tc.splatRgba[idx * 4];
                    f32 vals[4] = { px[0] / 255.0f, px[1] / 255.0f, px[2] / 255.0f, px[3] / 255.0f };
                    vals[ch & 3u] += w * std::clamp(str * 0.5f, 0.01f, 1.0f);
                    const f32 sum = (std::max)(vals[0] + vals[1] + vals[2] + vals[3], 1e-5f);
                    for (int k = 0; k < 4; ++k) px[k] = static_cast<u8>(std::clamp(vals[k] / sum, 0.0f, 1.0f) * 255.0f + 0.5f);
                }
                else
                {
                    switch (tc.brushMode)
                    {
                        case TerrainBrushMode::Raise:   tc.heights[idx] += w * str; break;
                        case TerrainBrushMode::Lower:   tc.heights[idx] -= w * str; break;
                        case TerrainBrushMode::Flatten: tc.heights[idx] += (targetFlat - tc.heights[idx]) * std::clamp(w * str, 0.0f, 1.0f); break;
                        case TerrainBrushMode::Smooth:
                        {
                            f32 avg = tc.heights[idx];
                            u32 cnt = 1;
                            if (gx > 0)       { avg += tc.heights[idx - 1]; ++cnt; }
                            if (gx + 1 < res) { avg += tc.heights[idx + 1]; ++cnt; }
                            if (gz > 0)       { avg += tc.heights[idx - res]; ++cnt; }
                            if (gz + 1 < res) { avg += tc.heights[idx + res]; ++cnt; }
                            tc.heights[idx] += (avg / cnt - tc.heights[idx]) * std::clamp(w * str, 0.0f, 1.0f);
                            break;
                        }
                        case TerrainBrushMode::Noise:
                            tc.heights[idx] += (valueNoise2D(wx * 0.2f, wz * 0.2f, tc.seed + 77) - 0.5f) * 2.0f * w * str;
                            break;
                        default: break;
                    }
                }
            }
        }
        if (minGx > maxGx) return;

        if (!isPaint)
        {
            // Rebuild only chunks touched by the brush footprint.
            for (u32 cz = 0; cz < tc.chunksPerSide; ++cz)
            {
                const u32 z0 = (cz * (res - 1)) / tc.chunksPerSide;
                const u32 z1 = ((cz + 1) * (res - 1)) / tc.chunksPerSide;
                if (maxGz + 1 < z0 || minGz > z1 + 1) continue;
                for (u32 cx = 0; cx < tc.chunksPerSide; ++cx)
                {
                    const u32 x0 = (cx * (res - 1)) / tc.chunksPerSide;
                    const u32 x1 = ((cx + 1) * (res - 1)) / tc.chunksPerSide;
                    if (maxGx + 1 < x0 || minGx > x1 + 1) continue;
                    const u32 ci = cz * tc.chunksPerSide + cx;
                    if (ci < tc.chunkMeshIds.size() && tc.chunkMeshIds[ci] != 0)
                    {
                        assets.updateMesh(tc.chunkMeshIds[ci], buildChunkMesh(tc, cx, cz), false);
                    }
                }
            }
        }
        else if (MaterialAsset* ma = assets.material(tc.terrainMaterialId))
        {
            static u64 s_paintRev = 1;
            const std::string p = std::format("generated://terrain/splat_paint_{}", ++s_paintRev);
            tc.splatTextureId = assets.addTexture(p, "Terrain Splat", tc.splatRgba.data(), tc.resolution, tc.resolution,
                                                  TextureKind::Linear, hashBytes(tc.splatRgba.data(), tc.splatRgba.size()));
            ma->baseColorTexture.id = tc.splatTextureId;
            ma->normalTexture.id    = 0;  // the live layers again until the next megatexture bake
            ma->flags               = 1u;
            tc.megatextureReady     = false;
        }
        (void)device;
    }
}
