#include <Acheron/Content/ImpostorAsset.h>
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/World/Scene.h>
#include <Acheron/Content/TextureCooker.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Gfx/GfxDevice.h>
#include <Acheron/Gfx/UploadManager.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <format>
#include <fstream>

namespace acheron::content
{
    namespace
    {
        constexpr DXGI_FORMAT kFormats[kImpostorTextures] = { DXGI_FORMAT_BC3_UNORM_SRGB, DXGI_FORMAT_BC5_UNORM, DXGI_FORMAT_BC5_UNORM };

        void forRows(JobSystem* jobs, u32 count, const std::function<void(u32)>& body)
        {
            if (jobs && count > 1) jobs->parallelFor(count, 1, [&](usize b, usize e) { for (usize i = b; i < e; ++i) body(static_cast<u32>(i)); });
            else for (u32 i = 0; i < count; ++i) body(i);
        }

        struct Texel
        {
            Vec4 color{ 0, 0, 0, 0 };
            Vec4 surface{ 0, 0, 0, 0 };  // normal, depth
            f32 coverage{ 0 };
        };
        using TileLevel = std::vector<Texel>;

        Vec4 add(const Vec4& a, const Vec4& b, f32 w) { return { a.x + b.x * w, a.y + b.y * w, a.z + b.z * w, a.w + b.w * w }; }
        Vec4 mul(const Vec4& a, f32 s) { return { a.x * s, a.y * s, a.z * s, a.w * s }; }

        // Share of the tile a bilinear lookup of coverage * scale puts above 0.5 (sub x sub samples per texel). A sample
        // near the edge counts in part, so the share grows smoothly with the scale and the search below is not biased.
        f32 coveredShare(const TileLevel& t, u32 size, f32 scale, u32 sub = 4)
        {
            f64 sum = 0.0;
            const auto at = [&](i32 x, i32 y) {
                x = std::clamp(x, 0, static_cast<i32>(size) - 1);
                y = std::clamp(y, 0, static_cast<i32>(size) - 1);
                return (std::min)(t[static_cast<usize>(y) * size + x].coverage * scale, 1.0f);
            };
            const u32 n = size * sub;
            const f32 step = 1.0f / static_cast<f32>(sub);
            for (u32 sy = 0; sy < n; ++sy)
            {
                const f32 fy = (static_cast<f32>(sy) + 0.5f) * step - 0.5f;
                const i32 y0 = static_cast<i32>(std::floor(fy));
                const f32 ty = fy - static_cast<f32>(y0);
                for (u32 sx = 0; sx < n; ++sx)
                {
                    const f32 fx = (static_cast<f32>(sx) + 0.5f) * step - 0.5f;
                    const i32 x0 = static_cast<i32>(std::floor(fx));
                    const f32 tx = fx - static_cast<f32>(x0);
                    const f32 c00 = at(x0, y0), c10 = at(x0 + 1, y0), c01 = at(x0, y0 + 1), c11 = at(x0 + 1, y0 + 1);
                    const f32 a = (c00 * (1 - tx) + c10 * tx) * (1 - ty) + (c01 * (1 - tx) + c11 * tx) * ty;
                    const f32 change = (std::abs((c10 - c00) * (1 - ty) + (c11 - c01) * ty) + std::abs((c01 - c00) * (1 - tx) + (c11 - c10) * tx)) * step;  // over one sample
                    sum += change > 1e-5f ? std::clamp(0.5f + (a - 0.5f) / change, 0.0f, 1.0f) : (a > 0.5f ? 1.0f : 0.0f);
                }
            }
            return static_cast<f32>(sum / (static_cast<f64>(n) * n));
        }

        // Mips of one view. Pull: coverage-weighted averages down to 1 texel. Push: texels nothing covers take their
        // parent's value, so filtering never mixes in empty texels. Then each mip's coverage is scaled until it covers
        // the same share of the view as mip 0 (after Castano, "Computing Alpha Mipmaps", 2010), else thin parts vanish far away.
        void buildTile(std::vector<TileLevel>& levels, u32 tile, u32 mips)
        {
            for (u32 size = tile / 2; size > 0; size /= 2)
            {
                const TileLevel& src = levels.back();
                TileLevel dst(static_cast<usize>(size) * size);
                for (u32 y = 0; y < size; ++y)
                {
                    for (u32 x = 0; x < size; ++x)
                    {
                        Texel o{};
                        for (u32 k = 0; k < 4; ++k)
                        {
                            const Texel& s = src[static_cast<usize>(y * 2 + (k >> 1)) * size * 2 + x * 2 + (k & 1)];
                            o.color    = add(o.color, s.color, s.coverage);
                            o.surface  = add(o.surface, s.surface, s.coverage);
                            o.coverage += s.coverage;
                        }
                        if (o.coverage > 0.0f)
                        {
                            o.color    = mul(o.color, 1.0f / o.coverage);
                            o.surface  = mul(o.surface, 1.0f / o.coverage);
                            o.coverage *= 0.25f;
                        }
                        dst[static_cast<usize>(y) * size + x] = o;
                    }
                }
                levels.push_back(std::move(dst));
            }
            for (usize l = levels.size() - 1; l-- > 0;)
            {
                const u32 size = tile >> l;
                for (u32 y = 0; y < size; ++y)
                {
                    for (u32 x = 0; x < size; ++x)
                    {
                        Texel& t = levels[l][static_cast<usize>(y) * size + x];
                        if (t.coverage > 0.0f) continue;
                        const Texel& p = levels[l + 1][static_cast<usize>(y / 2) * (size / 2) + x / 2];
                        t.color   = p.color;
                        t.surface = p.surface;
                    }
                }
            }
            f32 target = 0.0f;
            for (const Texel& t : levels[0]) target += t.coverage;
            target /= static_cast<f32>(levels[0].size());
            for (u32 m = 0; m < mips; ++m)
            {
                TileLevel& t = levels[m];
                if (target <= 0.0f) break;
                f32 lo = 0.25f, hi = 8.0f;
                for (u32 i = 0; i < 12; ++i)
                {
                    const f32 mid = std::sqrt(lo * hi);
                    (coveredShare(t, tile >> m, mid) < target * 0.999f ? lo : hi) = mid;
                }
                const f32 s = std::sqrt(lo * hi);
                for (Texel& x : t) x.coverage = (std::min)(x.coverage * s, 1.0f);
            }
        }

        u8 unorm8(f32 v) { return static_cast<u8>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); }
        f32 toSrgb(f32 v) { return v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f; }

        // Same mapping as OctEncode in WorldShared.hlsli.
        void octEncode(const Vec4& n, f32& x, f32& y)
        {
            const f32 l1 = (std::max)(std::abs(n.x) + std::abs(n.y) + std::abs(n.z), 1e-6f);
            x = n.x / l1;
            y = n.y / l1;
            if (n.z < 0.0f)
            {
                const f32 ox = x, oy = y;
                x = (1.0f - std::abs(oy)) * (ox >= 0.0f ? 1.0f : -1.0f);
                y = (1.0f - std::abs(ox)) * (oy >= 0.0f ? 1.0f : -1.0f);
            }
        }
    }

    u64 impostorKey(u64 meshId, u64 materialId) { return gfx::hashCombine(gfx::hashCombine(0x10C7A4EDull, meshId), materialId); }

    std::string impostorPath(u64 meshId, u64 materialId) { return std::format("impostor://{:016x}_{:016x}", meshId, materialId); }

    u64 impostorSourceHash(const MeshAsset& mesh, const MaterialAsset& mat, bool fullSphere)
    {
        u64 h = gfx::hashCombine(kImpostorVersion, (u64{ kImpostorFrames } << 32) | kImpostorTile);
        h = gfx::hashCombine(h, fullSphere ? 1u : 0u);
        h = hashBytes(mesh.cpuVertices.data(), mesh.cpuVertices.size() * sizeof(Vertex), h);
        h = hashBytes(mesh.cpuIndices.data(), mesh.cpuIndices.size() * sizeof(u32), h);
        const f32 f[] = { mat.baseColor.x, mat.baseColor.y, mat.baseColor.z, mat.metallic, mat.roughness, mat.normalStrength, mat.uvScale };
        h = hashBytes(f, sizeof(f), h);
        const u64 t[] = { mat.baseColorTexture.id, mat.normalTexture.id, mat.metallicRoughnessTexture.id, mat.materialGraph.id };
        return hashBytes(t, sizeof(t), h);
    }

    u64 impostorSourceHash(const ImpostorRequest& r)
    {
        u64 h = impostorSourceHash(*r.mesh, *r.material, r.fullSphere);
        for (const ImpostorPart& p : r.more) h = gfx::hashCombine(h, impostorSourceHash(*p.mesh, *p.material, r.fullSphere));
        return r.pictures ? gfx::hashCombine(h, r.pictures) : h;
    }

    Vec4 sphereAround(const Vec4& a, const Vec4& b)
    {
        const Vec3 way = b.xyz() - a.xyz();
        const f32 d = way.length();
        if (d + b.w <= a.w) return a;
        if (d + a.w <= b.w) return b;
        const f32 radius = 0.5f * (d + a.w + b.w);
        return Vec4(a.xyz() + way * ((radius - a.w) / d), radius);
    }

    std::filesystem::path impostorCachePath(u64 meshId, u64 materialId, u64 sourceHash)
    {
        return derivedDataDirectory() / "Impostors" / std::format("{:016x}_{:016x}.achimp", impostorKey(meshId, materialId), sourceHash);
    }

    std::vector<u8> cookImpostor(ImpostorHeader header, const ImpostorBakeImage& image, JobSystem* jobs)
    {
        const u32 frames = header.frames, tile = header.tile, mips = header.mips, atlas = frames * tile;
        std::vector<std::vector<TileLevel>> tiles(static_cast<usize>(frames) * frames);
        forRows(jobs, frames * frames, [&](u32 i) {
            const u32 ox = (i % frames) * tile, oy = (i / frames) * tile;
            TileLevel base(static_cast<usize>(tile) * tile);
            for (u32 y = 0; y < tile; ++y)
            {
                for (u32 x = 0; x < tile; ++x)
                {
                    const usize s = static_cast<usize>(oy + y) * atlas + ox + x;
                    base[static_cast<usize>(y) * tile + x] = { image.color[s], image.surface[s], image.coverage[s] };
                }
            }
            tiles[i].push_back(std::move(base));
            buildTile(tiles[i], tile, mips);
        });

        u64 offset = sizeof(ImpostorHeader);
        for (u32 t = 0; t < kImpostorTextures; ++t)
        {
            for (u32 m = 0; m < mips; ++m)
            {
                const u32 blocks = (atlas >> m) / 4;
                header.levels[t][m] = { offset, blocks * blocks * 16, blocks * 16 };
                offset += header.levels[t][m].size;
            }
        }
        std::vector<u8> out(offset);
        std::memcpy(out.data(), &header, sizeof(header));

        for (u32 m = 0; m < mips; ++m)
        {
            const u32 size = tile >> m, blocks = (atlas >> m) / 4;
            forRows(jobs, blocks, [&](u32 by) {
                for (u32 bx = 0; bx < blocks; ++bx)
                {
                    u8 rgba[64], channel[5][16];  // roughness, normal x, normal y, depth, coverage
                    for (u32 k = 0; k < 16; ++k)
                    {
                        const u32 x = bx * 4 + (k & 3), y = by * 4 + (k >> 2);
                        const Texel& t = tiles[static_cast<usize>(y / size) * frames + x / size][m][static_cast<usize>(y % size) * size + x % size];
                        rgba[k * 4 + 0] = unorm8(toSrgb(std::clamp(t.color.x, 0.0f, 1.0f)));
                        rgba[k * 4 + 1] = unorm8(toSrgb(std::clamp(t.color.y, 0.0f, 1.0f)));
                        rgba[k * 4 + 2] = unorm8(toSrgb(std::clamp(t.color.z, 0.0f, 1.0f)));
                        rgba[k * 4 + 3] = 255;
                        f32 nx, ny;
                        octEncode(t.surface, nx, ny);
                        channel[0][k] = unorm8(t.color.w);
                        channel[1][k] = unorm8(nx * 0.5f + 0.5f);
                        channel[2][k] = unorm8(ny * 0.5f + 0.5f);
                        channel[3][k] = unorm8(t.surface.w);
                        channel[4][k] = unorm8(t.coverage);
                    }
                    const usize at = static_cast<usize>(by) * blocks * 16 + static_cast<usize>(bx) * 16;
                    u8* a = out.data() + header.levels[0][m].offset + at;
                    u8* n = out.data() + header.levels[1][m].offset + at;
                    u8* d = out.data() + header.levels[2][m].offset + at;
                    encodeBC4(channel[0], a);
                    encodeBC1(rgba, a + 8);
                    encodeBC4(channel[1], n);
                    encodeBC4(channel[2], n + 8);
                    encodeBC4(channel[3], d);
                    encodeBC4(channel[4], d + 8);
                }
            });
        }
        return out;
    }

    bool parseImpostorHeader(const u8* bytes, usize size, ImpostorHeader& h)
    {
        if (!bytes || size < sizeof(ImpostorHeader)) return false;
        std::memcpy(&h, bytes, sizeof(h));
        if (h.magic != kImpostorMagic || h.version != kImpostorVersion) return false;
        if (h.frames < 2 || h.frames > 32 || h.tile < 16 || h.tile > 512 || (h.tile & (h.tile - 1)) != 0 || h.mips == 0 || h.mips > kImpostorMips || (h.tile >> (h.mips - 1)) < 4) return false;
        if (!(h.sphere.w > 0.0f)) return false;
        for (u32 t = 0; t < kImpostorTextures; ++t)
        {
            for (u32 m = 0; m < h.mips; ++m)
            {
                const auto& l = h.levels[t][m];
                const u32 blocks = ((h.frames * h.tile) >> m) / 4;
                if (l.rowPitch != blocks * 16 || l.size != blocks * blocks * 16 || l.offset < sizeof(h) || l.offset > size || l.size > size - l.offset) return false;
            }
        }
        return true;
    }

    bool writeFileAtomic(const std::filesystem::path& file, const std::vector<u8>& bytes)
    {
        std::error_code ec;
        std::filesystem::create_directories(file.parent_path(), ec);
        std::filesystem::path tmp = file;
        tmp += ".tmp";
        {
            std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
            if (!f || !f.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) return false;
        }
        std::filesystem::rename(tmp, file, ec);
        if (ec) std::filesystem::remove(tmp, ec);
        return std::filesystem::exists(file, ec);
    }

    bool readWholeFile(const std::filesystem::path& file, std::vector<u8>& bytes)
    {
        std::ifstream f(file, std::ios::binary | std::ios::ate);
        if (!f) return false;
        bytes.resize(static_cast<usize>(f.tellg()));
        f.seekg(0);
        return static_cast<bool>(f.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())));
    }

    std::string checkImpostorCook()
    {
        // One view with vertical bars 2 texels wide every 8 texels: 25 % coverage; mip 2 has them half covered, which plain mips lose.
        ImpostorHeader h{};
        h.frames = 2;
        h.tile   = 128;
        h.sphere = { 0, 0, 0, 2 };
        const u32 atlas = h.frames * h.tile;
        ImpostorBakeImage img;
        img.color.assign(static_cast<usize>(atlas) * atlas, Vec4{ 1, 0, 1, 1 });  // magenta = must never show up
        img.surface.assign(img.color.size(), Vec4{ 0, 0, 0, 0 });
        img.coverage.assign(img.color.size(), 0.0f);
        for (u32 y = 0; y < atlas; ++y)
        {
            for (u32 x = 0; x < atlas; ++x)
            {
                if ((x % h.tile) % 8 >= 2) continue;
                const usize i = static_cast<usize>(y) * atlas + x;
                img.color[i]    = { 0.2f, 0.5f, 0.1f, 0.6f };
                img.surface[i]  = { 0, 1, 0, 0.5f };
                img.coverage[i] = 1.0f;
            }
        }
        std::vector<TileLevel> levels(1);
        for (u32 y = 0; y < h.tile; ++y)
            for (u32 x = 0; x < h.tile; ++x)
            {
                const usize i = static_cast<usize>(y) * atlas + x;
                levels[0].push_back({ img.color[i], img.surface[i], img.coverage[i] });
            }
        buildTile(levels, h.tile, h.mips);
        for (u32 m = 0; m < h.mips; ++m)
        {
            const f32 share = coveredShare(levels[m], h.tile >> m, 1.0f, 16);
            const f32 tolerance = m < 3 ? 0.05f : 1.0f;  // bars below a texel are uniform coverage: all or nothing
            if (std::abs(share - 0.25f) > tolerance) return std::format("mip {} covers {:.3f} of the view, expected 0.25", m, share);
            for (const Texel& t : levels[m])
                if (std::abs(t.color.x - 0.2f) > 1e-3f || std::abs(t.color.y - 0.5f) > 1e-3f) return std::format("mip {} has an unfilled texel", m);
        }
        std::vector<u8> bytes = cookImpostor(h, img, nullptr);
        ImpostorHeader back{};
        if (!parseImpostorHeader(bytes.data(), bytes.size(), back) || back.frames != h.frames || back.sphere.w != 2.0f) return "header round trip failed";
        if (parseImpostorHeader(bytes.data(), bytes.size() - 1, back)) return "a truncated file was accepted";
        bytes[4] ^= 0xFF;
        if (parseImpostorHeader(bytes.data(), bytes.size(), back)) return "another version was accepted";
        return {};
    }

    // ---- AssetDatabase: registration ---------------------------------------------------------
    std::vector<ImpostorRequest> wantedImpostors(const world::Scene& scene, AssetDatabase& assets)
    {
        std::vector<ImpostorRequest> out;
        const auto materialOf = [&](u64 id) { return assets.material(assets.material(id) ? id : assets.defaultMaterial); };
        const auto want = [&](u64 meshId, u64 materialId, bool full, std::initializer_list<std::pair<u64, u64>> more = {}) {
            const MeshAsset* mesh    = assets.mesh(meshId);
            const MaterialAsset* mat = materialOf(materialId);
            if (!mesh || !mat || mesh->cpuVertices.empty() || mesh->skinned) return;
            auto it = std::find_if(out.begin(), out.end(), [&](const ImpostorRequest& r) { return r.mesh == mesh && r.material == mat; });  // a handful of pairs
            if (it == out.end()) it = out.insert(out.end(), { mesh, mat, false });
            it->fullSphere |= full;
            if (it->more.empty())
                for (const auto& [m, t] : more)
                    if (const MeshAsset* part = assets.mesh(m); part && !part->cpuVertices.empty() && !part->skinned) it->more.push_back({ part, materialOf(t) });
        };
        const auto pictures = [&](const MaterialAsset& m, u64& h) {
            for (const u64 id : { m.baseColorTexture.id, m.normalTexture.id, m.metallicRoughnessTexture.id })
                if (const TextureAsset* t = id ? assets.texture(id) : nullptr; t && t->contentHash) h = gfx::hashCombine(h, t->contentHash);
        };
        const auto& reg = scene.registry();
        reg.each<world::FoliageComponent>([&](ecs::EntityId, const world::FoliageComponent& fc) { if (fc.impostor) want(fc.mesh.id, fc.material.id, false); });
        reg.each<world::MeshRendererComponent>([&](ecs::EntityId, const world::MeshRendererComponent& mr) { if (mr.impostor) want(mr.mesh.id, mr.material.id, true); });
        reg.each<world::BiomeSpeciesComponent>([&](ecs::EntityId, const world::BiomeSpeciesComponent& b) { if (b.enabled && b.impostor) want(b.mesh.id, b.material.id, false, { { b.mesh2.id, b.material2.id }, { b.mesh3.id, b.material3.id }, { b.mesh4.id, b.material4.id } }); });  // T11.3
        for (ImpostorRequest& r : out)
        {
            pictures(*r.material, r.pictures);
            for (const ImpostorPart& p : r.more) if (p.material) pictures(*p.material, r.pictures);
        }
        return out;
    }

    bool AssetDatabase::addImpostor(const u8* bytes, usize size, const std::string& file)
    {
        ImpostorHeader h{};
        if (!parseImpostorHeader(bytes, size, h))
        {
            ACH_LOG_WARN("Assets", "Impostor '{}' is damaged or from another version.", file);
            return false;
        }
        const u64 key = impostorKey(h.meshId, h.materialId);
        auto a = std::make_unique<ImpostorAsset>();
        a->header = h;
        a->file   = file;
        a->path   = impostorPath(h.meshId, h.materialId);
        static constexpr const char* kNames[kImpostorTextures] = { "Color", "Normal", "Depth" };
        for (u32 t = 0; t < kImpostorTextures; ++t)
        {
            gfx::TextureDesc td{};
            td.width = td.height = h.frames * h.tile;
            td.mipLevels = static_cast<u16>(h.mips);
            td.format    = kFormats[t];
            td.usage     = gfx::TextureUsage::ShaderResource;
            td.name      = std::format("Impostor.{}.{:08x}", kNames[t], static_cast<u32>(key));
            a->textures[t] = m_device.createTexture(td);
            a->srv[t]      = m_device.get(a->textures[t]).srv;
            std::array<gfx::SubresourceData, kImpostorMips> subs{};
            for (u32 m = 0; m < h.mips; ++m)
            {
                const auto& l = h.levels[t][m];
                subs[m] = { bytes + l.offset, l.rowPitch, l.size };
                a->gpuBytes += l.size;
            }
            m_device.uploads().uploadTexture(a->textures[t], std::span<const gfx::SubresourceData>(subs.data(), h.mips));
        }
        auto& slot = m_impostors[key];
        if (slot) for (gfx::TextureHandle old : slot->textures) m_device.destroy(old);
        slot = std::move(a);
        ++m_impostorRevision;
        return true;
    }

    const ImpostorAsset* AssetDatabase::impostor(u64 meshId, u64 materialId) const
    {
        const auto it = m_impostors.find(impostorKey(meshId, materialId));
        return it != m_impostors.end() ? it->second.get() : nullptr;
    }
}
