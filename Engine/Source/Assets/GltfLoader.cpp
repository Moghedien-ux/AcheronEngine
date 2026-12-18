#include <Acheron/Assets/GltfLoader.h>
#include <Acheron/Assets/AssetManager.h>
#include <Acheron/Core/Json.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/RHI/D3D12Texture.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <unordered_map>
#include <unordered_set>

namespace acheron
{
    namespace
    {
        std::atomic<u32> g_gltfImportSeq{ 1u };

        std::vector<u8> readBinaryFile(const std::filesystem::path& p)
        {
            std::ifstream f(p, std::ios::binary);
            if (!f.is_open()) return {};
            return { std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>() };
        }

        std::string urlDecode(std::string_view uri)
        {
            auto hexVal = [](char c) -> i32 {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
                if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
                return -1;
            };
            std::string out;
            out.reserve(uri.size());
            for (usize i = 0; i < uri.size(); ++i)
            {
                if (uri[i] == '%' && i + 2 < uri.size())
                {
                    const i32 hi = hexVal(uri[i + 1]);
                    const i32 lo = hexVal(uri[i + 2]);
                    if (hi >= 0 && lo >= 0)
                    {
                        out.push_back(static_cast<char>((hi << 4) | lo));
                        i += 2;
                        continue;
                    }
                }
                out.push_back(uri[i]);
            }
            return out;
        }

        std::filesystem::path resolveExternalFile(const std::filesystem::path& baseDir, std::string_view rawUri)
        {
            namespace fs = std::filesystem;
            const std::string decoded = urlDecode(rawUri);
            const fs::path rel(decoded);
            const fs::path leaf = rel.filename();
            const std::array<fs::path, 4> candidates = {
                baseDir / rel,
                baseDir / leaf,
                baseDir / "textures" / leaf,
                baseDir / "Textures" / leaf
            };
            for (const auto& c : candidates)
            {
                std::error_code ec;
                if (!c.empty() && fs::exists(c, ec) && fs::is_regular_file(c, ec))
                    return c;
            }
            return baseDir / rel;
        }

        std::vector<u8> decodeBase64(std::string_view input)
        {
            static constexpr i8 kLut[256] = {
                -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
                -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,62,-1,-1,-1,63,52,53,54,55,56,57,58,59,60,61,-1,-1,-1,-1,-1,-1,
                -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,-1,-1,-1,-1,-1,
                -1,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,41,42,43,44,45,46,47,48,49,50,51,-1,-1,-1,-1,-1,
                -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
                -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
                -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
                -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1
            };
            std::vector<u8> out;
            out.reserve((input.size() * 3) / 4);
            u32 val = 0;
            i32 valb = -8;
            for (unsigned char c : input)
            {
                const i8 d = kLut[c];
                if (d == -1) continue;
                val = (val << 6) + static_cast<u32>(d);
                valb += 6;
                if (valb >= 0)
                {
                    out.push_back(static_cast<u8>((val >> valb) & 0xFFu));
                    valb -= 8;
                }
            }
            return out;
        }

        u32 componentByteSize(i32 compType) noexcept
        {
            switch (compType)
            {
                case 5120: case 5121: return 1; // BYTE / UBYTE
                case 5122: case 5123: return 2; // SHORT / USHORT
                case 5125: case 5126: return 4; // UINT / FLOAT
                default: return 4;
            }
        }

        u32 typeComponentCount(const std::string& type) noexcept
        {
            if (type == "SCALAR") return 1;
            if (type == "VEC2")   return 2;
            if (type == "VEC3")   return 3;
            if (type == "VEC4")   return 4;
            if (type == "MAT4")   return 16;
            return 1;
        }

        struct AccessorReader
        {
            const u8* base{ nullptr };
            usize stride{ 0 };
            usize count{ 0 };
            i32 compType{ 5126 };
            u32 numComps{ 1 };
            bool normalized{ false };

            bool valid() const noexcept { return base != nullptr && count > 0; }

            f32 readFloat(usize elem, u32 comp) const noexcept
            {
                if (!base || elem >= count || comp >= numComps) return 0.0f;
                const u8* p = base + elem * stride + static_cast<usize>(comp) * componentByteSize(compType);
                switch (compType)
                {
                    case 5126: { f32 v; std::memcpy(&v, p, 4); return std::isfinite(v) ? v : 0.0f; }
                    case 5121: return normalized ? (static_cast<f32>(*p) / 255.0f) : static_cast<f32>(*p);
                    case 5123: { u16 v; std::memcpy(&v, p, 2); return normalized ? (static_cast<f32>(v) / 65535.0f) : static_cast<f32>(v); }
                    case 5120: { const f32 v = static_cast<f32>(*reinterpret_cast<const i8*>(p)); return normalized ? (std::max)(v / 127.0f, -1.0f) : v; }
                    case 5122: { i16 v; std::memcpy(&v, p, 2); return normalized ? (std::max)(static_cast<f32>(v) / 32767.0f, -1.0f) : static_cast<f32>(v); }
                    case 5125: { u32 v; std::memcpy(&v, p, 4); return static_cast<f32>(v); }
                    default: return 0.0f;
                }
            }

            u32 readUint(usize elem, u32 comp = 0) const noexcept
            {
                if (!base || elem >= count || comp >= numComps) return 0u;
                const u8* p = base + elem * stride + static_cast<usize>(comp) * componentByteSize(compType);
                switch (compType)
                {
                    case 5121: return *p;
                    case 5123: { u16 v; std::memcpy(&v, p, 2); return v; }
                    case 5125: { u32 v; std::memcpy(&v, p, 4); return v; }
                    case 5120: { const i8 v = *reinterpret_cast<const i8*>(p); return v > 0 ? static_cast<u32>(v) : 0u; }
                    case 5122: { i16 v; std::memcpy(&v, p, 2); return v > 0 ? static_cast<u32>(v) : 0u; }
                    default: return 0u;
                }
            }
        };

        std::string sanitizeGltfName(std::string s, std::string_view fallback)
        {
            if (s.empty()) return std::string(fallback);
            for (char& ch : s)
            {
                const unsigned char uc = static_cast<unsigned char>(ch);
                if (uc <= 32 || ch == '"' || ch == '\\') ch = '_';
            }
            return s;
        }

        std::string chooseUniqueStem(const std::string& rawStem, const AssetManager& assets)
        {
            auto prefixUsed = [&](const std::string& prefix) -> bool {
                const std::string p = prefix + "_";
                for (const auto& n : assets.listMeshNames())
                    if (n.rfind(p, 0) == 0) return true;
                for (const auto& n : assets.listMaterialNames())
                    if (n.rfind(p, 0) == 0) return true;
                for (const auto& n : assets.listTextureNames())
                    if (n.rfind(p, 0) == 0) return true;
                for (const auto& n : assets.listSkeletonNames())
                    if (n.rfind(p, 0) == 0) return true;
                return false;
            };

            if (!prefixUsed(rawStem)) return rawStem;
            for (u32 attempt = 0; attempt < 1000u; ++attempt)
            {
                const std::string cand = rawStem + "_" + std::to_string(g_gltfImportSeq.fetch_add(1u));
                if (!prefixUsed(cand)) return cand;
            }
            return rawStem + "_" + std::to_string(g_gltfImportSeq.fetch_add(1u));
        }

        std::pair<MaterialHandle, std::string> getOrCreateDefaultImportedMaterial(AssetManager& assets)
        {
            constexpr const char* kDefaultMatName = "ImportedDefaultMat";
            if (const MaterialHandle existing = assets.findMaterial(kDefaultMatName); existing.isValid())
                return { existing, kDefaultMatName };

            Material def{};
            def.name                     = kDefaultMatName;
            def.shadingModel             = ShadingModel::DefaultLit;
            def.baseColor                = { 0.82f, 0.82f, 0.82f, 1.0f };
            def.metallic                 = 0.0f;
            def.roughness                = 0.55f;
            def.ao                       = 1.0f;
            def.normalStrength           = 0.0f;
            def.albedoTexture            = assets.whiteTexture();
            def.normalTexture            = assets.flatNormalTexture();
            def.metallicRoughnessTexture = assets.whiteTexture();
            def.albedoTexName            = "White";
            def.normalTexName            = "FlatNormal";
            def.mrTexName                = "White";
            return { assets.createMaterial(std::move(def)), kDefaultMatName };
        }

        AccessorReader makeAccessor(
            const JsonValue& root,
            const std::vector<std::vector<u8>>& buffers,
            i32 accessorIndex,
            std::deque<std::vector<u8>>& sparseStorage)
        {
            AccessorReader r{};
            const auto& accessors = root["accessors"];
            const auto& views     = root["bufferViews"];
            if (accessorIndex < 0 || static_cast<usize>(accessorIndex) >= accessors.size()) return r;

            const auto& acc = accessors[static_cast<usize>(accessorIndex)];
            r.count      = acc["count"].asUint(0);
            r.compType   = acc["componentType"].asInt(5126);
            r.numComps   = typeComponentCount(acc["type"].asString());
            r.normalized = acc["normalized"].asBool(false);
            if (r.count == 0) return AccessorReader{};

            const usize elemSize = static_cast<usize>(r.numComps) * componentByteSize(r.compType);

            // Handle glTF 2.0 sparse accessors (with or without a base bufferView)
            const auto& sparse = acc["sparse"];
            if (sparse.isObject())
            {
                std::vector<u8> dense(r.count * elemSize, 0u);
                const i32 baseBvIdx = acc["bufferView"].asInt(-1);
                if (baseBvIdx >= 0 && static_cast<usize>(baseBvIdx) < views.size())
                {
                    const auto& bv = views[static_cast<usize>(baseBvIdx)];
                    const i32 bufIdx = bv["buffer"].asInt(0);
                    const usize srcStride = bv["byteStride"].asUint(static_cast<u32>(elemSize));
                    const usize srcOff = bv["byteOffset"].asUint(0) + acc["byteOffset"].asUint(0);
                    if (bufIdx >= 0 && static_cast<usize>(bufIdx) < buffers.size() &&
                        srcOff + (r.count - 1) * srcStride + elemSize <= buffers[static_cast<usize>(bufIdx)].size())
                    {
                        const u8* src = buffers[static_cast<usize>(bufIdx)].data() + srcOff;
                        for (usize e = 0; e < r.count; ++e)
                            std::memcpy(dense.data() + e * elemSize, src + e * srcStride, elemSize);
                    }
                }

                const usize spCount = sparse["count"].asUint(0);
                const auto& spIndices = sparse["indices"];
                const auto& spValues  = sparse["values"];
                const i32 idxBv = spIndices["bufferView"].asInt(-1);
                const i32 valBv = spValues["bufferView"].asInt(-1);
                if (spCount > 0 && idxBv >= 0 && valBv >= 0 &&
                    static_cast<usize>(idxBv) < views.size() &&
                    static_cast<usize>(valBv) < views.size())
                {
                    const auto& ibv = views[static_cast<usize>(idxBv)];
                    const auto& vbv = views[static_cast<usize>(valBv)];
                    const i32 iBuf = ibv["buffer"].asInt(0);
                    const i32 vBuf = vbv["buffer"].asInt(0);
                    const i32 iCompType = spIndices["componentType"].asInt(5123);
                    const usize iElemSz = componentByteSize(iCompType);
                    const usize iStr = ibv["byteStride"].asUint(static_cast<u32>(iElemSz));
                    const usize vStr = vbv["byteStride"].asUint(static_cast<u32>(elemSize));
                    const usize iOff = ibv["byteOffset"].asUint(0) + spIndices["byteOffset"].asUint(0);
                    const usize vOff = vbv["byteOffset"].asUint(0) + spValues["byteOffset"].asUint(0);
                    if (iBuf >= 0 && vBuf >= 0 &&
                        static_cast<usize>(iBuf) < buffers.size() && static_cast<usize>(vBuf) < buffers.size() &&
                        iOff + (spCount - 1) * iStr + iElemSz <= buffers[static_cast<usize>(iBuf)].size() &&
                        vOff + (spCount - 1) * vStr + elemSize <= buffers[static_cast<usize>(vBuf)].size())
                    {
                        const u8* iPtr = buffers[static_cast<usize>(iBuf)].data() + iOff;
                        const u8* vPtr = buffers[static_cast<usize>(vBuf)].data() + vOff;
                        for (usize s = 0; s < spCount; ++s)
                        {
                            u32 dstIdx = 0u;
                            const u8* ip = iPtr + s * iStr;
                            if (iCompType == 5121) dstIdx = *ip;
                            else if (iCompType == 5123) { u16 u; std::memcpy(&u, ip, 2); dstIdx = u; }
                            else if (iCompType == 5125) { std::memcpy(&dstIdx, ip, 4); }
                            if (dstIdx < r.count)
                                std::memcpy(dense.data() + static_cast<usize>(dstIdx) * elemSize, vPtr + s * vStr, elemSize);
                        }
                    }
                }

                sparseStorage.push_back(std::move(dense));
                r.base   = sparseStorage.back().data();
                r.stride = elemSize;
                return r;
            }

            const i32 bvIdx = acc["bufferView"].asInt(-1);
            if (bvIdx < 0 || static_cast<usize>(bvIdx) >= views.size()) return AccessorReader{};

            const auto& bv = views[static_cast<usize>(bvIdx)];
            const i32 bufIdx = bv["buffer"].asInt(0);
            if (bufIdx < 0 || static_cast<usize>(bufIdx) >= buffers.size()) return AccessorReader{};

            r.stride = bv["byteStride"].asUint(static_cast<u32>(elemSize));
            if (r.stride == 0) r.stride = elemSize;
            const usize offset = bv["byteOffset"].asUint(0) + acc["byteOffset"].asUint(0);
            if (offset + (r.count - 1) * r.stride + elemSize > buffers[static_cast<usize>(bufIdx)].size())
                return AccessorReader{};

            r.base = buffers[static_cast<usize>(bufIdx)].data() + offset;
            return r;
        }
    }

    Result<GltfImportResult> GltfLoader::importFile(const std::string& filePath, AssetManager& assets)
    {
        namespace fs = std::filesystem;
        const fs::path path(filePath);
        const fs::path baseDir = path.parent_path();
        const std::string rawStem = sanitizeGltfName(path.stem().string(), "GltfAsset");
        const std::string stem = chooseUniqueStem(rawStem, assets);

        const auto fileBytes = readBinaryFile(path);
        if (fileBytes.empty()) return std::unexpected("Failed to read glTF/GLB file: " + filePath);

        std::string jsonText;
        std::vector<u8> glbBinChunk;

        // Detect GLB binary container (magic 'glTF' = 0x46546C67)
        if (fileBytes.size() >= 12 && std::memcmp(fileBytes.data(), "glTF", 4) == 0)
        {
            usize cursor = 12;
            while (cursor + 8 <= fileBytes.size())
            {
                u32 chunkLen = 0, chunkType = 0;
                std::memcpy(&chunkLen, fileBytes.data() + cursor, 4);
                std::memcpy(&chunkType, fileBytes.data() + cursor + 4, 4);
                cursor += 8;
                if (cursor + chunkLen > fileBytes.size()) break;

                if (chunkType == 0x4E4F534Au) // JSON
                {
                    jsonText.assign(reinterpret_cast<const char*>(fileBytes.data() + cursor), chunkLen);
                }
                else if (chunkType == 0x004E4942u) // BIN
                {
                    glbBinChunk.assign(fileBytes.begin() + static_cast<std::ptrdiff_t>(cursor),
                                       fileBytes.begin() + static_cast<std::ptrdiff_t>(cursor + chunkLen));
                }
                cursor += chunkLen;
            }
        }
        else
        {
            jsonText.assign(reinterpret_cast<const char*>(fileBytes.data()), fileBytes.size());
        }

        auto parsed = JsonValue::parse(jsonText);
        if (!parsed) return std::unexpected("glTF JSON parse error: " + parsed.error());
        const JsonValue& root = *parsed;

        // Fail fast with an actionable error if unsupported mesh compression is required
        const auto& reqExts = root["extensionsRequired"];
        if (reqExts.isArray())
        {
            for (usize i = 0; i < reqExts.size(); ++i)
            {
                const std::string& ext = reqExts[i].asString();
                if (ext == "KHR_draco_mesh_compression" || ext == "EXT_meshopt_compression")
                {
                    return std::unexpected("glTF file requires unsupported compression extension '" + ext +
                                           "'. Re-export as uncompressed glTF/GLB.");
                }
            }
        }

        // Load all buffers (GLB chunk, data URI, or URL-decoded external .bin)
        const auto& jBuffers = root["buffers"];
        std::vector<std::vector<u8>> buffers(jBuffers.size());
        for (usize i = 0; i < jBuffers.size(); ++i)
        {
            const std::string& uri = jBuffers[i]["uri"].asString();
            if (uri.empty() && i == 0 && !glbBinChunk.empty())
            {
                buffers[i] = glbBinChunk;
            }
            else if (uri.rfind("data:", 0) == 0)
            {
                const usize comma = uri.find(',');
                if (comma != std::string::npos) buffers[i] = decodeBase64(std::string_view(uri).substr(comma + 1));
            }
            else if (!uri.empty())
            {
                buffers[i] = readBinaryFile(resolveExternalFile(baseDir, uri));
            }
        }

        // Helper to resolve glTF image source index (supports EXT_texture_webp & KHR_texture_basisu lookup)
        auto resolveImageIndex = [&](i32 texIdx) -> i32 {
            const auto& jTexs = root["textures"];
            if (texIdx < 0 || static_cast<usize>(texIdx) >= jTexs.size()) return -1;
            const auto& jt = jTexs[static_cast<usize>(texIdx)];
            i32 imgIdx = jt["source"].asInt(-1);
            if (imgIdx < 0) imgIdx = jt["extensions"]["EXT_texture_webp"]["source"].asInt(-1);
            if (imgIdx < 0) imgIdx = jt["extensions"]["KHR_texture_basisu"]["source"].asInt(-1);
            return imgIdx;
        };

        auto decodeImageRGBA8 = [&](i32 imgIdx, u32& outW, u32& outH, std::vector<u8>& outPixels) -> bool {
            const auto& jImgs = root["images"];
            if (imgIdx < 0 || static_cast<usize>(imgIdx) >= jImgs.size()) return false;
            const auto& img = jImgs[static_cast<usize>(imgIdx)];
            const std::string& mime = img["mimeType"].asString();
            if (mime == "image/ktx2")
            {
                ACH_LOG_WARN("Assets", "glTF image {} uses KTX2/BasisU compression which is not supported by WIC; skipping.", imgIdx);
                return false;
            }

            const std::string& uri = img["uri"].asString();
            Result<std::vector<u8>> dec = std::unexpected("No image source");

            if (!uri.empty())
            {
                if (uri.rfind("data:", 0) == 0)
                {
                    const usize comma = uri.find(',');
                    if (comma != std::string::npos)
                    {
                        const auto bytes = decodeBase64(std::string_view(uri).substr(comma + 1));
                        dec = rhi::GpuTexture::decodeMemoryWIC(bytes.data(), bytes.size(), outW, outH);
                    }
                }
                else
                {
                    dec = rhi::GpuTexture::decodeFileWIC(resolveExternalFile(baseDir, uri).string(), outW, outH);
                }
            }
            else if (img.contains("bufferView"))
            {
                const i32 bvIdx = img["bufferView"].asInt(-1);
                const auto& views = root["bufferViews"];
                if (bvIdx >= 0 && static_cast<usize>(bvIdx) < views.size())
                {
                    const auto& bv = views[static_cast<usize>(bvIdx)];
                    const i32 bIdx = bv["buffer"].asInt(0);
                    const usize off = bv["byteOffset"].asUint(0);
                    const usize len = bv["byteLength"].asUint(0);
                    if (bIdx >= 0 && static_cast<usize>(bIdx) < buffers.size() && off + len <= buffers[static_cast<usize>(bIdx)].size())
                    {
                        dec = rhi::GpuTexture::decodeMemoryWIC(buffers[static_cast<usize>(bIdx)].data() + off, len, outW, outH);
                    }
                }
            }

            if (!dec)
            {
                ACH_LOG_WARN("Assets", "Failed to decode glTF image {}: {}", imgIdx, dec.error());
                return false;
            }
            outPixels = std::move(*dec);
            return true;
        };

        // Helper to load a glTF texture index into Acheron's bindless texture heap
        std::unordered_map<i32, std::pair<TextureHandle, std::string>> loadedTextures;
        auto resolveGltfTexture = [&](i32 texIdx, bool srgb) -> std::pair<TextureHandle, std::string> {
            const i32 imgIdx = resolveImageIndex(texIdx);
            if (imgIdx < 0) return { {}, "" };
            const i32 cacheKey = imgIdx * 2 + (srgb ? 1 : 0);
            if (auto it = loadedTextures.find(cacheKey); it != loadedTextures.end()) return it->second;

            const std::string texName = stem + "_Tex_" + std::to_string(imgIdx) + (srgb ? "_sRGB" : "_Lin");
            u32 w = 0, h = 0;
            std::vector<u8> pixels;
            if (!decodeImageRGBA8(imgIdx, w, h, pixels)) return { {}, "" };

            const TextureHandle th = assets.createTextureFromRGBA8(texName, w, h, pixels.data(), srgb);
            if (th.isValid())
            {
                loadedTextures[cacheKey] = { th, texName };
                return { th, texName };
            }
            return { {}, "" };
        };

        std::unordered_map<u64, std::pair<TextureHandle, std::string>> loadedPackedMr;
        auto resolveMetallicRoughnessAo = [&](i32 mrTexIdx, i32 occTexIdx, f32 occStrength) -> std::pair<TextureHandle, std::string> {
            const i32 mrImg  = resolveImageIndex(mrTexIdx);
            const i32 occImg = resolveImageIndex(occTexIdx);
            if (mrImg < 0 && occImg < 0) return { {}, "" };

            const f32 clStr = std::clamp(occStrength, 0.0f, 1.0f);
            const u32 strQ = static_cast<u32>(std::round(clStr * 255.0f));
            const u64 pairKey = (static_cast<u64>(static_cast<u32>(mrImg + 1)) << 40) |
                                (static_cast<u64>(static_cast<u32>(occImg + 1)) << 16) |
                                static_cast<u64>(strQ);
            if (auto it = loadedPackedMr.find(pairKey); it != loadedPackedMr.end()) return it->second;

            std::vector<u8> mrPix, occPix;
            u32 w = 0, h = 0, ow = 0, oh = 0;
            const bool hasMr  = (mrImg >= 0) && decodeImageRGBA8(mrImg, w, h, mrPix);
            const bool hasOcc = (occImg >= 0) && decodeImageRGBA8(occImg, ow, oh, occPix);
            if (!hasMr && !hasOcc) return { {}, "" };

            if (!hasMr)
            {
                w = ow; h = oh;
                mrPix.resize(static_cast<usize>(w) * h * 4, 255u);
            }

            const usize pxCount = static_cast<usize>(w) * h;
            if (hasOcc)
            {
                // Guard against packed ORM textures whose R (AO) channel was authored as all-zero
                bool occAllZero = false;
                if (occImg == mrImg)
                {
                    u64 rSum = 0;
                    const usize step = (std::max<usize>)(1, pxCount / 1024);
                    usize samples = 0;
                    for (usize i = 0; i < pxCount; i += step)
                    {
                        rSum += occPix[i * 4 + 0];
                        ++samples;
                    }
                    if (samples > 0 && (rSum / samples) < 4) occAllZero = true;
                }

                for (u32 y = 0; y < h; ++y)
                {
                    const u32 oy = (oh == h) ? y : (y * oh) / h;
                    for (u32 x = 0; x < w; ++x)
                    {
                        const u32 ox = (ow == w) ? x : (x * ow) / w;
                        const u8 rawOcc = occAllZero ? 255u : occPix[(static_cast<usize>(oy) * ow + ox) * 4 + 0];
                        const f32 baked = 255.0f * (1.0f - clStr) + static_cast<f32>(rawOcc) * clStr;
                        mrPix[(static_cast<usize>(y) * w + x) * 4 + 0] =
                            static_cast<u8>(std::clamp(static_cast<i32>(std::round(baked)), 0, 255));
                    }
                }
            }
            else
            {
                // glTF 2.0 metallicRoughnessTexture without occlusionTexture omits AO in R (often 0 -> black!).
                u64 rSum = 0;
                const usize step = (std::max<usize>)(1, pxCount / 1024);
                usize samples = 0;
                for (usize i = 0; i < pxCount; i += step)
                {
                    rSum += mrPix[i * 4 + 0];
                    ++samples;
                }
                if (samples > 0 && (rSum / samples) < 245)
                {
                    for (usize i = 0; i < pxCount; ++i) mrPix[i * 4 + 0] = 255u;
                }
            }

            const std::string texName = stem + "_MR_" + std::to_string(mrImg) + "_" + std::to_string(occImg) + "_s" + std::to_string(strQ);
            const TextureHandle th = assets.createTextureFromRGBA8(texName, w, h, mrPix.data(), false);
            if (th.isValid())
            {
                loadedPackedMr[pairKey] = { th, texName };
                return { th, texName };
            }
            return { {}, "" };
        };

        std::unordered_map<u64, std::pair<TextureHandle, std::string>> loadedSpecGlossRough;
        auto resolveSpecGlossRoughness = [&](i32 sgTexIdx, f32 glossFactor) -> std::pair<TextureHandle, std::string> {
            const i32 sgImg = resolveImageIndex(sgTexIdx);
            if (sgImg < 0) return { {}, "" };
            const u32 gQ = static_cast<u32>(std::round(std::clamp(glossFactor, 0.0f, 1.0f) * 255.0f));
            const u64 key = (static_cast<u64>(static_cast<u32>(sgImg)) << 16) | gQ;
            if (auto it = loadedSpecGlossRough.find(key); it != loadedSpecGlossRough.end()) return it->second;

            u32 w = 0, h = 0;
            std::vector<u8> pixels;
            if (!decodeImageRGBA8(sgImg, w, h, pixels)) return { {}, "" };

            const usize pxCount = static_cast<usize>(w) * h;
            const f32 clGloss = std::clamp(glossFactor, 0.0f, 1.0f);
            for (usize i = 0; i < pxCount; ++i)
            {
                const f32 g = (static_cast<f32>(pixels[i * 4 + 3]) / 255.0f) * clGloss;
                const f32 r = std::clamp(1.0f - g, 0.04f, 1.0f);
                pixels[i * 4 + 0] = 255u; // AO
                pixels[i * 4 + 1] = static_cast<u8>(std::clamp(static_cast<i32>(std::round(r * 255.0f)), 0, 255)); // Roughness
                pixels[i * 4 + 2] = 0u;   // Dielectric (spec-gloss conversion)
                pixels[i * 4 + 3] = 255u;
            }

            const std::string texName = stem + "_SG_" + std::to_string(sgImg) + "_g" + std::to_string(gQ);
            const TextureHandle th = assets.createTextureFromRGBA8(texName, w, h, pixels.data(), false);
            if (th.isValid())
            {
                loadedSpecGlossRough[key] = { th, texName };
                return { th, texName };
            }
            return { {}, "" };
        };

        // Import Materials
        const auto& jMats = root["materials"];
        std::vector<std::pair<MaterialHandle, std::string>> matHandles;
        std::unordered_map<std::string, u32> matNameCounts;
        for (usize i = 0; i < jMats.size(); ++i)
        {
            const auto& jm = jMats[i];
            Material mat{};
            std::string rawMatName = jm["name"].asString().empty()
                ? (stem + "_Mat_" + std::to_string(i))
                : (stem + "_" + jm["name"].asString());
            rawMatName = sanitizeGltfName(std::move(rawMatName), stem + "_Mat");
            const u32 dupCount = matNameCounts[rawMatName]++;
            mat.name = (dupCount > 0) ? (rawMatName + "_" + std::to_string(dupCount)) : rawMatName;

            mat.shadingModel   = ShadingModel::DefaultLit;
            mat.baseColor      = { 1.0f, 1.0f, 1.0f, 1.0f };
            mat.ao             = 1.0f;
            mat.normalStrength = 0.0f;

            const auto& pbr = jm["pbrMetallicRoughness"];
            const auto& specGloss = jm["extensions"]["KHR_materials_pbrSpecularGlossiness"];
            const bool hasSpecGlossObj = specGloss.isObject();
            const bool pbrHasContent = pbr.isObject() &&
                (pbr.contains("baseColorTexture") || pbr.contains("baseColorFactor") ||
                 pbr.contains("metallicRoughnessTexture") || pbr.contains("metallicFactor") ||
                 pbr.contains("roughnessFactor"));
            const bool useSpecGloss = hasSpecGlossObj &&
                (!pbrHasContent || (!pbr["baseColorTexture"].isObject() && specGloss["diffuseTexture"].isObject()));

            const i32 mrTexIdx = (!useSpecGloss && pbr.isObject() && pbr["metallicRoughnessTexture"].isObject())
                ? pbr["metallicRoughnessTexture"]["index"].asInt(-1)
                : -1;

            if (!useSpecGloss && pbr.isObject())
            {
                if (pbr["baseColorFactor"].isArray() && pbr["baseColorFactor"].size() >= 4)
                {
                    mat.baseColor = {
                        pbr["baseColorFactor"][0].asFloat(1.0f),
                        pbr["baseColorFactor"][1].asFloat(1.0f),
                        pbr["baseColorFactor"][2].asFloat(1.0f),
                        pbr["baseColorFactor"][3].asFloat(1.0f)
                    };
                }
                if (pbr.contains("metallicFactor"))
                    mat.metallic = std::clamp(pbr["metallicFactor"].asFloat(1.0f), 0.0f, 1.0f);
                else
                    mat.metallic = (mrTexIdx >= 0) ? 1.0f : 0.0f;

                mat.roughness = std::clamp(pbr["roughnessFactor"].asFloat((mrTexIdx >= 0) ? 1.0f : 0.65f), 0.04f, 1.0f);
            }
            else if (useSpecGloss)
            {
                if (specGloss["diffuseFactor"].isArray() && specGloss["diffuseFactor"].size() >= 4)
                {
                    mat.baseColor = {
                        specGloss["diffuseFactor"][0].asFloat(1.0f),
                        specGloss["diffuseFactor"][1].asFloat(1.0f),
                        specGloss["diffuseFactor"][2].asFloat(1.0f),
                        specGloss["diffuseFactor"][3].asFloat(1.0f)
                    };
                }
                mat.metallic  = 0.0f;
                const f32 glossFactor = std::clamp(specGloss["glossinessFactor"].asFloat(0.5f), 0.0f, 1.0f);
                if (specGloss["specularGlossinessTexture"].isObject())
                {
                    auto [sgH, sgN] = resolveSpecGlossRoughness(specGloss["specularGlossinessTexture"]["index"].asInt(-1), glossFactor);
                    if (sgH.isValid())
                    {
                        mat.metallicRoughnessTexture = sgH;
                        mat.mrTexName                = sgN;
                        mat.roughness                = 1.0f;
                    }
                    else
                    {
                        mat.roughness = std::clamp(1.0f - glossFactor, 0.04f, 1.0f);
                    }
                }
                else
                {
                    mat.roughness = std::clamp(1.0f - glossFactor, 0.04f, 1.0f);
                }
            }
            else
            {
                mat.metallic  = 0.0f;
                mat.roughness = 0.60f;
            }

            i32 baseColorTexIdx = -1;
            const auto& bcTexObj = useSpecGloss ? specGloss["diffuseTexture"] : pbr["baseColorTexture"];
            if (bcTexObj.isObject())
            {
                baseColorTexIdx = bcTexObj["index"].asInt(-1);
                auto [h, tn] = resolveGltfTexture(baseColorTexIdx, true);
                if (h.isValid()) { mat.albedoTexture = h; mat.albedoTexName = tn; }

                const auto& xf = bcTexObj["extensions"]["KHR_texture_transform"];
                if (xf.isObject())
                {
                    if (xf["offset"].isArray() && xf["offset"].size() >= 2)
                        mat.uvOffset = { xf["offset"][0].asFloat(0.0f), xf["offset"][1].asFloat(0.0f) };
                    if (xf["scale"].isArray() && xf["scale"].size() >= 2)
                        mat.uvTiling = { xf["scale"][0].asFloat(1.0f), xf["scale"][1].asFloat(1.0f) };
                }
            }

            const i32 occTexIdx = jm["occlusionTexture"].isObject() ? jm["occlusionTexture"]["index"].asInt(-1) : -1;
            const f32 occStrength = jm["occlusionTexture"].isObject() ? jm["occlusionTexture"]["strength"].asFloat(1.0f) : 1.0f;
            if (mrTexIdx >= 0 || (occTexIdx >= 0 && !useSpecGloss))
            {
                auto [h, tn] = resolveMetallicRoughnessAo(mrTexIdx, occTexIdx, occStrength);
                if (h.isValid())
                {
                    mat.metallicRoughnessTexture = h;
                    mat.mrTexName = tn;
                }
            }
            mat.ao = 1.0f; // Baked with exact glTF lerp(1, texOcc, strength) into texMR.r

            if (jm["normalTexture"].isObject())
            {
                auto [h, tn] = resolveGltfTexture(jm["normalTexture"]["index"].asInt(-1), false);
                if (h.isValid())
                {
                    mat.normalTexture  = h;
                    mat.normalTexName  = tn;
                    mat.normalStrength = jm["normalTexture"]["scale"].asFloat(1.0f);
                }
            }

            const f32 extEmissiveStr = jm["extensions"]["KHR_materials_emissive_strength"].isObject()
                ? jm["extensions"]["KHR_materials_emissive_strength"]["emissiveStrength"].asFloat(1.0f)
                : 1.0f;

            if (jm["emissiveFactor"].isArray() && jm["emissiveFactor"].size() >= 3)
            {
                mat.emissiveColor = {
                    jm["emissiveFactor"][0].asFloat(0.0f),
                    jm["emissiveFactor"][1].asFloat(0.0f),
                    jm["emissiveFactor"][2].asFloat(0.0f)
                };
            }
            if (jm["emissiveTexture"].isObject())
            {
                const i32 emTexIdx = jm["emissiveTexture"]["index"].asInt(-1);
                const i32 emImg = resolveImageIndex(emTexIdx);
                const i32 bcImg = resolveImageIndex(baseColorTexIdx);
                auto [h, tn] = resolveGltfTexture(emTexIdx, true);
                if (h.isValid() && mat.emissiveColor.lengthSq() > 1e-4f)
                {
                    if (emImg >= 0 && emImg == bcImg && extEmissiveStr <= 1.0f)
                        mat.emissiveStrength = 0.05f;
                    else
                        mat.emissiveStrength = extEmissiveStr * 0.35f;
                }
            }
            else if (mat.emissiveColor.lengthSq() > 1e-4f)
            {
                mat.emissiveStrength = extEmissiveStr;
            }

            if (jm["extensions"]["KHR_materials_clearcoat"].isObject())
            {
                const auto& cc = jm["extensions"]["KHR_materials_clearcoat"];
                mat.clearcoat          = cc["clearcoatFactor"].asFloat(0.0f);
                mat.clearcoatRoughness = cc["clearcoatRoughnessFactor"].asFloat(0.1f);
            }

            if (jm["doubleSided"].asBool(false)) mat.doubleSided = true;
            const std::string alphaMode = jm["alphaMode"].asString();
            if (alphaMode == "MASK")
                mat.alphaCutoff = jm["alphaCutoff"].asFloat(0.5f);
            else if (alphaMode == "BLEND")
                mat.doubleSided = true;

            if (jm["extensions"]["KHR_materials_unlit"].isObject())
                mat.shadingModel = ShadingModel::Unlit;

            const std::string nameCopy = mat.name;
            matHandles.emplace_back(assets.createMaterial(std::move(mat)), nameCopy);
        }

        GltfImportResult result{};
        result.assetName = stem;

        const auto& jNodes = root["nodes"];
        const auto& jSkins = root["skins"];
        const auto& jMeshes = root["meshes"];
        std::unordered_map<i32, i32> nodeParent; // child node index -> parent node index
        for (usize ni = 0; ni < jNodes.size(); ++ni)
        {
            const auto& ch = jNodes[ni]["children"];
            for (usize ci = 0; ci < ch.size(); ++ci)
                nodeParent[ch[ci].asInt(-1)] = static_cast<i32>(ni);
        }

        auto localMatrix = [&](const JsonValue& n) -> Mat4 {
            if (n["matrix"].isArray() && n["matrix"].size() >= 16)
            {
                const auto& a = n["matrix"];
                const DirectX::XMMATRIX M = DirectX::XMMatrixSet(
                    a[0].asFloat(),  a[1].asFloat(),  a[2].asFloat(),  a[3].asFloat(),
                    a[4].asFloat(),  a[5].asFloat(),  a[6].asFloat(),  a[7].asFloat(),
                    a[8].asFloat(),  a[9].asFloat(),  a[10].asFloat(), a[11].asFloat(),
                    a[12].asFloat(), a[13].asFloat(), a[14].asFloat(), a[15].asFloat());
                return Mat4(M);
            }
            Vec3 t{ 0.0f, 0.0f, 0.0f };
            Quat q = Quat::identity();
            Vec3 s{ 1.0f, 1.0f, 1.0f };
            if (n["translation"].isArray() && n["translation"].size() >= 3)
                t = { n["translation"][0].asFloat(), n["translation"][1].asFloat(), n["translation"][2].asFloat() };
            if (n["rotation"].isArray() && n["rotation"].size() >= 4)
                q = Quat{ n["rotation"][0].asFloat(), n["rotation"][1].asFloat(), n["rotation"][2].asFloat(), n["rotation"][3].asFloat() }.normalized();
            if (n["scale"].isArray() && n["scale"].size() >= 3)
                s = { n["scale"][0].asFloat(1), n["scale"][1].asFloat(1), n["scale"][2].asFloat(1) };
            return Mat4::trs(t, q, s);
        };

        std::unordered_map<i32, Mat4> worldCache;
        std::function<Mat4(i32)> worldOf = [&](i32 idx) -> Mat4 {
            if (auto it = worldCache.find(idx); it != worldCache.end()) return it->second;
            if (idx < 0 || static_cast<usize>(idx) >= jNodes.size()) return Mat4::identity();
            const Mat4 local = localMatrix(jNodes[static_cast<usize>(idx)]);
            Mat4 world = local;
            if (auto pit = nodeParent.find(idx); pit != nodeParent.end())
                world = local * worldOf(pit->second);
            worldCache[idx] = world;
            return world;
        };

        const DirectX::XMMATRIX flipZ = DirectX::XMMatrixScaling(1.0f, 1.0f, -1.0f);
        auto rhToLhMat = [&](const Mat4& rh) -> Mat4 {
            return Mat4(DirectX::XMMatrixMultiply(DirectX::XMMatrixMultiply(flipZ, rh.toXM()), flipZ));
        };

        auto decomposeNodeLh = [&](i32 nodeIdx, Vec3& outPos, Quat& outRot, Vec3& outScale) {
            outPos = { 0.0f, 0.0f, 0.0f };
            outRot = Quat::identity();
            outScale = { 1.0f, 1.0f, 1.0f };
            if (nodeIdx < 0 || static_cast<usize>(nodeIdx) >= jNodes.size()) return;
            const auto& jn = jNodes[static_cast<usize>(nodeIdx)];
            if (jn["matrix"].isArray() && jn["matrix"].size() >= 16)
            {
                const DirectX::XMMATRIX mLh = rhToLhMat(localMatrix(jn)).toXM();
                DirectX::XMVECTOR xs{}, xq{}, xt{};
                if (DirectX::XMMatrixDecompose(&xs, &xq, &xt, mLh))
                {
                    DirectX::XMFLOAT3 p{}, sc{};
                    DirectX::XMFLOAT4 rq{};
                    DirectX::XMStoreFloat3(&p, xt);
                    DirectX::XMStoreFloat4(&rq, xq);
                    DirectX::XMStoreFloat3(&sc, xs);
                    outPos   = { p.x, p.y, p.z };
                    outRot   = Quat{ rq.x, rq.y, rq.z, rq.w }.normalized();
                    outScale = { sc.x, sc.y, sc.z };
                }
                return;
            }
            if (jn["translation"].isArray() && jn["translation"].size() >= 3)
                outPos = { jn["translation"][0].asFloat(), jn["translation"][1].asFloat(), -jn["translation"][2].asFloat() };
            if (jn["rotation"].isArray() && jn["rotation"].size() >= 4)
                outRot = Quat{ -jn["rotation"][0].asFloat(), -jn["rotation"][1].asFloat(), jn["rotation"][2].asFloat(), jn["rotation"][3].asFloat() }.normalized();
            if (jn["scale"].isArray() && jn["scale"].size() >= 3)
                outScale = { jn["scale"][0].asFloat(1), jn["scale"][1].asFloat(1), jn["scale"][2].asFloat(1) };
        };

        std::deque<std::vector<u8>> sparseStorage;

        // Multi-Skin Skeletons: share skins[0] when subset/IBMs match, otherwise build dedicated skeleton
        struct ImportedSkin
        {
            std::unique_ptr<Skeleton> skel;
            std::unordered_map<i32, u32> nodeToBone;
            SkeletonHandle handle{};
            std::string name;
            i32 sharedTarget{ -1 };
            std::string defaultClipName;
        };

        std::vector<ImportedSkin> skins;
        auto resolveSkin = [&](i32 skinIdx) -> ImportedSkin* {
            if (skinIdx < 0 || static_cast<usize>(skinIdx) >= skins.size()) return nullptr;
            i32 idx = skinIdx;
            if (skins[static_cast<usize>(idx)].sharedTarget >= 0)
                idx = skins[static_cast<usize>(idx)].sharedTarget;
            return (idx >= 0 && static_cast<usize>(idx) < skins.size() && skins[static_cast<usize>(idx)].skel)
                ? &skins[static_cast<usize>(idx)]
                : nullptr;
        };

        std::function<i32(ImportedSkin&, i32, const Mat4&)> ensureBoneForNode =
            [&](ImportedSkin& sk, i32 nodeIdx, const Mat4& ibmLh) -> i32 {
            if (!sk.skel || nodeIdx < 0 || static_cast<usize>(nodeIdx) >= jNodes.size()) return -1;
            if (auto it = sk.nodeToBone.find(nodeIdx); it != sk.nodeToBone.end())
                return static_cast<i32>(it->second);

            i32 parentBoneIdx = -1;
            if (auto pit = nodeParent.find(nodeIdx); pit != nodeParent.end())
                parentBoneIdx = ensureBoneForNode(sk, pit->second, Mat4::identity());

            if (sk.skel->bones.size() >= kMaxBones) return -1;

            const u32 boneIdx = static_cast<u32>(sk.skel->bones.size());
            Bone b{};
            const auto& jn = jNodes[static_cast<usize>(nodeIdx)];
            b.name = jn["name"].asString().empty() ? ("NodeBone_" + std::to_string(boneIdx)) : jn["name"].asString();
            b.parentIndex = parentBoneIdx;
            decomposeNodeLh(nodeIdx, b.restPosition, b.restRotation, b.restScale);
            b.inverseBindMatrix = ibmLh;
            sk.skel->bones.push_back(std::move(b));
            sk.nodeToBone[nodeIdx] = boneIdx;
            return static_cast<i32>(boneIdx);
        };

        auto readIbmLh = [&](const AccessorReader& ibmR, usize bi) -> Mat4 {
            const DirectX::XMMATRIX ibmRh = DirectX::XMMatrixSet(
                ibmR.readFloat(bi, 0),  ibmR.readFloat(bi, 1),  ibmR.readFloat(bi, 2),  ibmR.readFloat(bi, 3),
                ibmR.readFloat(bi, 4),  ibmR.readFloat(bi, 5),  ibmR.readFloat(bi, 6),  ibmR.readFloat(bi, 7),
                ibmR.readFloat(bi, 8),  ibmR.readFloat(bi, 9),  ibmR.readFloat(bi, 10), ibmR.readFloat(bi, 11),
                ibmR.readFloat(bi, 12), ibmR.readFloat(bi, 13), ibmR.readFloat(bi, 14), ibmR.readFloat(bi, 15));
            return Mat4(DirectX::XMMatrixMultiply(DirectX::XMMatrixMultiply(flipZ, ibmRh), flipZ));
        };

        auto buildSkinHierarchy = [&](ImportedSkin& outSkin, const JsonValue& skinJson, const std::string& skelName) {
            const auto& joints = skinJson["joints"];
            outSkin.skel = std::make_unique<Skeleton>();
            outSkin.skel->name = skelName;

            const usize boneCount = (std::min)(joints.size(), usize{ kMaxBones });
            for (usize bi = 0; bi < boneCount; ++bi)
                outSkin.nodeToBone[joints[bi].asInt(-1)] = static_cast<u32>(bi);

            const auto ibmReader = makeAccessor(root, buffers, skinJson["inverseBindMatrices"].asInt(-1), sparseStorage);
            const bool hasIbm = ibmReader.valid() && ibmReader.numComps >= 16 && ibmReader.count >= boneCount;

            for (usize bi = 0; bi < boneCount; ++bi)
            {
                const i32 nodeIdx = joints[bi].asInt(-1);
                Bone b{};
                if (nodeIdx >= 0 && static_cast<usize>(nodeIdx) < jNodes.size())
                {
                    const auto& jn = jNodes[static_cast<usize>(nodeIdx)];
                    b.name = jn["name"].asString().empty() ? ("Bone_" + std::to_string(bi)) : jn["name"].asString();
                    decomposeNodeLh(nodeIdx, b.restPosition, b.restRotation, b.restScale);
                }
                if (hasIbm)
                    b.inverseBindMatrix = readIbmLh(ibmReader, bi);
                outSkin.skel->bones.push_back(std::move(b));
            }
            for (usize bi = 0; bi < boneCount; ++bi)
            {
                const i32 nodeIdx = joints[bi].asInt(-1);
                if (auto pit = nodeParent.find(nodeIdx); pit != nodeParent.end())
                {
                    if (auto bit = outSkin.nodeToBone.find(pit->second); bit != outSkin.nodeToBone.end())
                        outSkin.skel->bones[bi].parentIndex = static_cast<i32>(bit->second);
                    else
                        outSkin.skel->bones[bi].parentIndex = ensureBoneForNode(outSkin, pit->second, Mat4::identity());
                }
            }
            if (!hasIbm) outSkin.skel->computeBindPoseMatrices();
        };

        if (jSkins.isArray() && jSkins.size() > 0)
        {
            skins.resize(jSkins.size());
            buildSkinHierarchy(skins[0], jSkins[0], stem + "_Skeleton");

            const auto ibm0Reader = makeAccessor(root, buffers, jSkins[0]["inverseBindMatrices"].asInt(-1), sparseStorage);
            const bool hasIbm0 = ibm0Reader.valid() && ibm0Reader.numComps >= 16;

            for (usize si = 1; si < jSkins.size(); ++si)
            {
                const auto& jSkin = jSkins[si];
                const auto& sJoints = jSkin["joints"];
                const auto ibmSiReader = makeAccessor(root, buffers, jSkin["inverseBindMatrices"].asInt(-1), sparseStorage);
                const bool hasIbmSi = ibmSiReader.valid() && ibmSiReader.numComps >= 16 && ibmSiReader.count >= sJoints.size();

                bool canShare0 = sJoints.isArray();
                if (canShare0)
                {
                    for (usize bi = 0; bi < sJoints.size(); ++bi)
                    {
                        const i32 jn = sJoints[bi].asInt(-1);
                        auto it0 = skins[0].nodeToBone.find(jn);
                        if (it0 == skins[0].nodeToBone.end())
                        {
                            canShare0 = false;
                            break;
                        }
                        if (hasIbm0 && hasIbmSi)
                        {
                            const Mat4 ibmSi = readIbmLh(ibmSiReader, bi);
                            const Mat4& ibm0 = skins[0].skel->bones[it0->second].inverseBindMatrix;
                            f32 maxDiff = 0.0f;
                            const f32* a = &ibmSi.m._11;
                            const f32* b = &ibm0.m._11;
                            for (int c = 0; c < 16; ++c) maxDiff = (std::max)(maxDiff, std::abs(a[c] - b[c]));
                            if (maxDiff > 0.02f)
                            {
                                canShare0 = false;
                                break;
                            }
                        }
                    }
                }

                if (canShare0)
                    skins[si].sharedTarget = 0;
                else
                    buildSkinHierarchy(skins[si], jSkin, stem + "_Skeleton_" + std::to_string(si));
            }
        }

        // Collect all drawable mesh instances via active scene hierarchy (preserves multi-instance parts!)
        struct MeshNodeEntry
        {
            i32 meshIdx{ -1 };
            i32 nodeIdx{ -1 };
            i32 skinIdx{ -1 };
        };
        std::vector<MeshNodeEntry> collectedNodes;
        {
            std::unordered_set<i32> visitedNodes;
            std::function<void(i32)> collectNodeTree = [&](i32 ni) {
                if (ni < 0 || static_cast<usize>(ni) >= jNodes.size()) return;
                if (!visitedNodes.insert(ni).second) return;
                const auto& jn = jNodes[static_cast<usize>(ni)];
                const i32 mIdx = jn["mesh"].asInt(-1);
                if (mIdx >= 0 && static_cast<usize>(mIdx) < jMeshes.size())
                    collectedNodes.push_back(MeshNodeEntry{ mIdx, ni, jn["skin"].asInt(-1) });
                const auto& ch = jn["children"];
                if (ch.isArray())
                {
                    for (usize ci = 0; ci < ch.size(); ++ci)
                        collectNodeTree(ch[ci].asInt(-1));
                }
            };

            const auto& jScenes = root["scenes"];
            const i32 defSceneIdx = root["scene"].asInt(0);
            if (jScenes.isArray() && defSceneIdx >= 0 && static_cast<usize>(defSceneIdx) < jScenes.size())
            {
                const auto& sNodes = jScenes[static_cast<usize>(defSceneIdx)]["nodes"];
                if (sNodes.isArray())
                {
                    for (usize i = 0; i < sNodes.size(); ++i)
                        collectNodeTree(sNodes[i].asInt(-1));
                }
            }
            if (collectedNodes.empty() && jNodes.isArray())
            {
                for (usize ni = 0; ni < jNodes.size(); ++ni)
                {
                    if (nodeParent.find(static_cast<i32>(ni)) == nodeParent.end())
                        collectNodeTree(static_cast<i32>(ni));
                }
            }
            if (collectedNodes.empty() && jNodes.isArray())
            {
                for (usize ni = 0; ni < jNodes.size(); ++ni)
                {
                    const i32 mIdx = jNodes[ni]["mesh"].asInt(-1);
                    if (mIdx >= 0 && static_cast<usize>(mIdx) < jMeshes.size())
                        collectedNodes.push_back(MeshNodeEntry{ mIdx, static_cast<i32>(ni), jNodes[ni]["skin"].asInt(-1) });
                }
            }
            if (collectedNodes.empty() && jMeshes.isArray())
            {
                for (usize mi = 0; mi < jMeshes.size(); ++mi)
                    collectedNodes.push_back(MeshNodeEntry{ static_cast<i32>(mi), -1, -1 });
            }
        }

        // Count mesh reuse across nodes so multi-instance meshes keep distinct Mesh names
        std::unordered_map<i32, u32> meshTotalInstances;
        for (const auto& entry : collectedNodes) ++meshTotalInstances[entry.meshIdx];
        std::unordered_map<i32, u32> meshSeenInstances;

        const auto defaultMatPair = getOrCreateDefaultImportedMaterial(assets);
        std::vector<i32> meshBoundSkin;
        meshBoundSkin.reserve(collectedNodes.size());
        std::unordered_map<std::string, u32> meshNameCounts;

        for (const auto& entry : collectedNodes)
        {
            const usize mi = static_cast<usize>(entry.meshIdx);
            const auto& jm = jMeshes[mi];
            const auto& prims = jm["primitives"];
            const i32 meshNode = entry.nodeIdx;
            const i32 nodeSkinIdx = entry.skinIdx;

            const u32 instSeq = meshSeenInstances[entry.meshIdx]++;
            const bool multiInstance = meshTotalInstances[entry.meshIdx] > 1u;
            std::string rawBaseName;
            if (multiInstance && meshNode >= 0 && !jNodes[static_cast<usize>(meshNode)]["name"].asString().empty())
                rawBaseName = stem + "_" + jNodes[static_cast<usize>(meshNode)]["name"].asString();
            else if (!jm["name"].asString().empty())
                rawBaseName = stem + "_" + jm["name"].asString();
            else
                rawBaseName = stem + "_Mesh_" + std::to_string(mi);
            if (multiInstance && instSeq > 0u)
                rawBaseName += "_inst_" + std::to_string(instSeq);
            std::string mName = sanitizeGltfName(std::move(rawBaseName), stem + "_Mesh");
            if (const u32 mDup = meshNameCounts[mName]++; mDup > 0u)
                mName += "_" + std::to_string(mDup);

            ImportedSkin* targetSkin = resolveSkin(nodeSkinIdx);
            const JsonValue* skinJointsPtr = (nodeSkinIdx >= 0 && jSkins.isArray() && static_cast<usize>(nodeSkinIdx) < jSkins.size())
                ? &jSkins[static_cast<usize>(nodeSkinIdx)]["joints"] : nullptr;

            auto remapSkinBone = [&](u32 localJ) -> u32 {
                if (!targetSkin) return 0u;
                if (skinJointsPtr && static_cast<usize>(localJ) < skinJointsPtr->size())
                {
                    const i32 jNode = (*skinJointsPtr)[static_cast<usize>(localJ)].asInt(-1);
                    if (auto bIt = targetSkin->nodeToBone.find(jNode); bIt != targetSkin->nodeToBone.end())
                        return bIt->second;
                    // Fallback for >256-bone rigs: walk upward to nearest mapped ancestor bone
                    i32 walk = jNode;
                    for (u32 depth = 0; depth < 64u && walk >= 0; ++depth)
                    {
                        auto pit = nodeParent.find(walk);
                        walk = (pit != nodeParent.end()) ? pit->second : -1;
                        if (walk >= 0)
                        {
                            if (auto aIt = targetSkin->nodeToBone.find(walk); aIt != targetSkin->nodeToBone.end())
                                return aIt->second;
                        }
                    }
                    return 0u;
                }
                return (localJ < kMaxBones) ? localJ : 0u;
            };

            std::vector<Vertex> mergedVerts;
            std::vector<u32> mergedIndices;
            std::vector<SubMesh> subMeshes;
            std::vector<MorphTarget> mergedMorphs;
            MaterialHandle primaryMat = defaultMatPair.first;
            std::string primaryMatName = defaultMatPair.second;
            bool anySkinned = false;

            for (usize pi = 0; pi < prims.size(); ++pi)
            {
                const auto& pr = prims[pi];
                const i32 mode = pr["mode"].asInt(4);
                if (mode < 4 || mode > 6) continue; // Ignore POINTS / LINES

                const auto& attrs = pr["attributes"];
                const auto posR = makeAccessor(root, buffers, attrs["POSITION"].asInt(-1), sparseStorage);
                if (!posR.valid())
                {
                    if (pr["extensions"].contains("KHR_draco_mesh_compression"))
                        return std::unexpected("glTF primitive uses unsupported KHR_draco_mesh_compression.");
                    continue;
                }

                const auto normR  = makeAccessor(root, buffers, attrs["NORMAL"].asInt(-1), sparseStorage);
                auto       uvR    = makeAccessor(root, buffers, attrs["TEXCOORD_0"].asInt(-1), sparseStorage);
                if (!uvR.valid())
                    uvR = makeAccessor(root, buffers, attrs["TEXCOORD_1"].asInt(-1), sparseStorage);
                const auto colR   = makeAccessor(root, buffers, attrs["COLOR_0"].asInt(-1), sparseStorage);
                const auto jntR   = makeAccessor(root, buffers, attrs["JOINTS_0"].asInt(-1), sparseStorage);
                const auto wgtR   = makeAccessor(root, buffers, attrs["WEIGHTS_0"].asInt(-1), sparseStorage);
                const auto idxR   = makeAccessor(root, buffers, pr["indices"].asInt(-1), sparseStorage);

                std::vector<Vertex> verts(posR.count);
                for (usize v = 0; v < posR.count; ++v)
                {
                    verts[v].position = { posR.readFloat(v, 0), posR.readFloat(v, 1), posR.readFloat(v, 2) };
                    if (normR.valid() && v < normR.count)
                        verts[v].normal = Vec3{ normR.readFloat(v, 0), normR.readFloat(v, 1), normR.readFloat(v, 2) };
                    if (uvR.valid() && v < uvR.count)
                        verts[v].texCoord = { uvR.readFloat(v, 0), uvR.readFloat(v, 1) };
                    if (colR.valid() && v < colR.count)
                        verts[v].color = { colR.readFloat(v, 0), colR.readFloat(v, 1), colR.readFloat(v, 2),
                                           colR.numComps >= 4 ? colR.readFloat(v, 3) : 1.0f };
                    if (targetSkin != nullptr && jntR.valid() && wgtR.valid() && v < jntR.count && v < wgtR.count)
                    {
                        anySkinned = true;
                        f32 w[4] = {
                            wgtR.readFloat(v, 0), wgtR.readFloat(v, 1),
                            wgtR.readFloat(v, 2), wgtR.readFloat(v, 3)
                        };
                        for (u32 k = 0; k < 4u; ++k)
                        {
                            if (!std::isfinite(w[k]) || w[k] < 1e-6f)
                            {
                                w[k] = 0.0f;
                                verts[v].boneIndices[k] = 0u;
                            }
                            else
                            {
                                verts[v].boneIndices[k] = remapSkinBone(jntR.readUint(v, k));
                            }
                        }
                        const f32 sum = w[0] + w[1] + w[2] + w[3];
                        verts[v].boneWeights = (sum > 1e-5f)
                            ? Vec4{ w[0] / sum, w[1] / sum, w[2] / sum, w[3] / sum }
                            : Vec4{ 1.0f, 0.0f, 0.0f, 0.0f };
                    }
                }

                std::vector<u32> rawIdx;
                if (idxR.valid())
                {
                    rawIdx.resize(idxR.count);
                    for (usize k = 0; k < idxR.count; ++k) rawIdx[k] = idxR.readUint(k);
                }
                else
                {
                    rawIdx.resize(verts.size());
                    for (usize k = 0; k < verts.size(); ++k) rawIdx[k] = static_cast<u32>(k);
                }

                // Expand TRIANGLES (4), TRIANGLE_STRIP (5), or TRIANGLE_FAN (6) with bounds safety
                std::vector<u32> indices;
                const u32 vertCap = static_cast<u32>(verts.size());
                auto pushTriIfValid = [&](u32 a, u32 b, u32 c) {
                    if (a < vertCap && b < vertCap && c < vertCap && a != b && b != c && a != c)
                    {
                        indices.push_back(a);
                        indices.push_back(b);
                        indices.push_back(c);
                    }
                };
                if (mode == 4)
                {
                    indices.reserve(rawIdx.size());
                    for (usize k = 0; k + 2 < rawIdx.size(); k += 3)
                        pushTriIfValid(rawIdx[k], rawIdx[k + 1], rawIdx[k + 2]);
                }
                else if (mode == 5 && rawIdx.size() >= 3)
                {
                    indices.reserve((rawIdx.size() - 2) * 3);
                    for (usize k = 0; k + 2 < rawIdx.size(); ++k)
                    {
                        if ((k & 1u) == 0u) pushTriIfValid(rawIdx[k], rawIdx[k + 1], rawIdx[k + 2]);
                        else                 pushTriIfValid(rawIdx[k], rawIdx[k + 2], rawIdx[k + 1]);
                    }
                }
                else if (mode == 6 && rawIdx.size() >= 3)
                {
                    indices.reserve((rawIdx.size() - 2) * 3);
                    for (usize k = 1; k + 1 < rawIdx.size(); ++k)
                        pushTriIfValid(rawIdx[0], rawIdx[k], rawIdx[k + 1]);
                }

                if (indices.empty()) continue;

                Mesh tmpPrim(mName + "_P" + std::to_string(pi));
                tmpPrim.setGeometry(std::move(verts), std::move(indices));
                if (!normR.valid()) tmpPrim.calculateNormals();
                tmpPrim.calculateTangents();

                const i32 matIdx = pr["material"].asInt(-1);
                MaterialHandle matH = defaultMatPair.first;
                std::string matName = defaultMatPair.second;
                if (matIdx >= 0 && static_cast<usize>(matIdx) < matHandles.size())
                {
                    matH    = matHandles[static_cast<usize>(matIdx)].first;
                    matName = matHandles[static_cast<usize>(matIdx)].second;
                }
                if (subMeshes.empty())
                {
                    primaryMat = matH;
                    primaryMatName = matName;
                }

                const u32 vOff = static_cast<u32>(mergedVerts.size());
                const u32 iSt  = static_cast<u32>(mergedIndices.size());
                mergedVerts.insert(mergedVerts.end(), tmpPrim.vertices().begin(), tmpPrim.vertices().end());
                for (u32 idx : tmpPrim.indices()) mergedIndices.push_back(vOff + idx);

                // Import glTF Morph Targets
                const auto& jTargets = pr["targets"];
                if (jTargets.isArray() && jTargets.size() > 0)
                {
                    if (mergedMorphs.size() < jTargets.size()) mergedMorphs.resize(jTargets.size());
                    for (usize ti = 0; ti < jTargets.size(); ++ti)
                    {
                        auto& mt = mergedMorphs[ti];
                        if (mt.name.empty()) mt.name = "Morph_" + std::to_string(ti);
                        mt.positionDeltas.resize(mergedVerts.size(), Vec3::zero());
                        mt.normalDeltas.resize(mergedVerts.size(), Vec3::zero());
                        const auto mpR = makeAccessor(root, buffers, jTargets[ti]["POSITION"].asInt(-1), sparseStorage);
                        const auto mnR = makeAccessor(root, buffers, jTargets[ti]["NORMAL"].asInt(-1), sparseStorage);
                        for (usize v = 0; v < posR.count; ++v)
                        {
                            if (mpR.valid() && v < mpR.count)
                                mt.positionDeltas[vOff + v] = { mpR.readFloat(v, 0), mpR.readFloat(v, 1), mpR.readFloat(v, 2) };
                            if (mnR.valid() && v < mnR.count)
                                mt.normalDeltas[vOff + v] = { mnR.readFloat(v, 0), mnR.readFloat(v, 1), mnR.readFloat(v, 2) };
                        }
                    }
                }

                subMeshes.push_back(SubMesh{
                    .name = tmpPrim.name(),
                    .indexStart = iSt,
                    .indexCount = static_cast<u32>(tmpPrim.indices().size()),
                    .materialSlot = static_cast<u32>(subMeshes.size()),
                    .defaultMaterialName = matName,
                    .bounds = tmpPrim.bounds()
                });
            }

            if (mergedIndices.empty()) continue;

            // Check if a non-skinned mesh is rigidly attached beneath a skeleton hierarchy
            i32 rigidBoneIdx = -1;
            i32 rigidSkinResolvedIdx = -1;
            if (!anySkinned && !skins.empty() && meshNode >= 0)
            {
                for (usize si = 0; si < skins.size() && rigidBoneIdx < 0; ++si)
                {
                    ImportedSkin* candSkin = resolveSkin(static_cast<i32>(si));
                    if (!candSkin) continue;
                    i32 walk = meshNode;
                    for (u32 depth = 0; depth < 64u && walk >= 0; ++depth)
                    {
                        if (candSkin->nodeToBone.find(walk) != candSkin->nodeToBone.end())
                        {
                            const Mat4 ibmNodeLh = rhToLhMat(worldOf(meshNode)).inverse();
                            rigidBoneIdx = ensureBoneForNode(*candSkin, meshNode, ibmNodeLh);
                            if (rigidBoneIdx >= 0)
                            {
                                rigidSkinResolvedIdx = (skins[si].sharedTarget >= 0) ? skins[si].sharedTarget : static_cast<i32>(si);
                            }
                            break;
                        }
                        auto pit = nodeParent.find(walk);
                        walk = (pit != nodeParent.end()) ? pit->second : -1;
                    }
                }
            }

            if (anySkinned)
            {
                // Per glTF 2.0 sec 3.7.3: ignore skinned mesh node transform; IBM + joints drive bind pose.
                for (Vertex& v : mergedVerts)
                {
                    v.position.z = -v.position.z;
                    if (v.normal.lengthSq() > 1e-8f)
                    {
                        v.normal.z = -v.normal.z;
                        v.normal = v.normal.normalized();
                    }
                }
                for (MorphTarget& mt : mergedMorphs)
                {
                    for (size_t i = 0; i < mergedVerts.size(); ++i)
                    {
                        mt.positionDeltas[i].z = -mt.positionDeltas[i].z;
                        mt.normalDeltas[i].z   = -mt.normalDeltas[i].z;
                    }
                }
            }
            else
            {
                const Mat4 world = (meshNode >= 0) ? worldOf(meshNode) : Mat4::identity();
                const Mat4 normalMat = world.inverse().transposed();
                const bool mirror = DirectX::XMVectorGetX(DirectX::XMMatrixDeterminant(world.toXM())) < 0.0f;
                for (Vertex& v : mergedVerts)
                {
                    v.position = world.transformPoint(v.position);
                    v.position.z = -v.position.z;
                    if (v.normal.lengthSq() > 1e-8f)
                    {
                        v.normal = normalMat.transformVector(v.normal);
                        v.normal.z = -v.normal.z;
                        v.normal = v.normal.normalized();
                    }
                    if (rigidBoneIdx >= 0)
                    {
                        v.boneIndices[0] = static_cast<u32>(rigidBoneIdx);
                        v.boneIndices[1] = 0u;
                        v.boneIndices[2] = 0u;
                        v.boneIndices[3] = 0u;
                        v.boneWeights    = { 1.0f, 0.0f, 0.0f, 0.0f };
                    }
                }
                for (MorphTarget& mt : mergedMorphs)
                {
                    for (size_t i = 0; i < mergedVerts.size(); ++i)
                    {
                        Vec3 pd = world.transformVector(mt.positionDeltas[i]);
                        pd.z = -pd.z;
                        mt.positionDeltas[i] = pd;
                        Vec3 nd = normalMat.transformVector(mt.normalDeltas[i]);
                        nd.z = -nd.z;
                        mt.normalDeltas[i] = nd;
                    }
                }
                if (mirror)
                {
                    for (size_t i = 0; i + 2 < mergedIndices.size(); i += 3)
                        std::swap(mergedIndices[i + 1], mergedIndices[i + 2]);
                }
            }

            // Recompute SubMesh bounds from transformed vertices
            for (auto& sm : subMeshes)
            {
                AABB smBox{};
                const u32 end = (std::min)(sm.indexStart + sm.indexCount, static_cast<u32>(mergedIndices.size()));
                for (u32 k = sm.indexStart; k < end; ++k)
                {
                    const u32 vi = mergedIndices[k];
                    if (vi < mergedVerts.size()) smBox.expand(mergedVerts[vi].position);
                }
                sm.bounds = smBox;
            }

            auto mesh = std::make_unique<Mesh>(mName);
            mesh->setGeometry(std::move(mergedVerts), std::move(mergedIndices));
            mesh->calculateTangents();
            mesh->clearSubMeshes();
            for (auto& sm : subMeshes) mesh->addSubMesh(std::move(sm));
            for (auto& mt : mergedMorphs) mesh->addMorphTarget(std::move(mt));
            mesh->calculateBounds();

            const MeshHandle mh = assets.registerMesh(std::move(mesh));
            i32 resolvedSkinIdx = -1;
            if (anySkinned && nodeSkinIdx >= 0 && static_cast<usize>(nodeSkinIdx) < skins.size())
                resolvedSkinIdx = (skins[static_cast<usize>(nodeSkinIdx)].sharedTarget >= 0) ? skins[static_cast<usize>(nodeSkinIdx)].sharedTarget : nodeSkinIdx;
            else if (rigidBoneIdx >= 0)
                resolvedSkinIdx = rigidSkinResolvedIdx;
            meshBoundSkin.push_back(resolvedSkinIdx);

            result.meshes.push_back(GltfImportedMesh{
                .name            = mName,
                .mesh            = mh,
                .material        = primaryMat,
                .meshName        = mName,
                .materialName    = primaryMatName,
                .skeleton        = {},
                .skeletonName    = "",
                .defaultClipName = ""
            });
        }

        // Register all unique skeletons and import animations (supporting STEP/LINEAR and CUBICSPLINE)
        const auto& jAnims = root["animations"];
        for (usize si = 0; si < skins.size(); ++si)
        {
            auto& sk = skins[si];
            if (sk.sharedTarget >= 0 || !sk.skel) continue;

            sk.name   = sk.skel->name;
            sk.handle = assets.registerSkeleton(std::move(sk.skel));
            if (si == 0)
            {
                result.skeleton     = sk.handle;
                result.skeletonName = sk.name;
            }

            if (sk.handle.isValid() && jAnims.isArray())
            {
                const std::string clipPrefix = (si == 0) ? (stem + "_") : (stem + "_S" + std::to_string(si) + "_");
                for (usize ai = 0; ai < jAnims.size(); ++ai)
                {
                    const auto& ja = jAnims[ai];
                    auto clip = std::make_unique<AnimationClip>();
                    clip->name = ja["name"].asString().empty()
                        ? (clipPrefix + "Anim_" + std::to_string(ai))
                        : sanitizeGltfName(clipPrefix + ja["name"].asString(), clipPrefix + "Anim");
                    clip->duration = 0.0f;
                    clip->looping  = true;

                    std::unordered_map<u32, BoneTrack> tracksByBone;
                    const auto& samplers = ja["samplers"];
                    const auto& channels = ja["channels"];
                    for (usize ci = 0; ci < channels.size(); ++ci)
                    {
                        const auto& ch = channels[ci];
                        const i32 targetNode = ch["target"]["node"].asInt(-1);
                        const std::string& pathStr = ch["target"]["path"].asString();
                        auto bit = sk.nodeToBone.find(targetNode);
                        if (bit == sk.nodeToBone.end()) continue;

                        const i32 sIdx = ch["sampler"].asInt(-1);
                        if (sIdx < 0 || static_cast<usize>(sIdx) >= samplers.size()) continue;
                        const auto& smp = samplers[static_cast<usize>(sIdx)];

                        const auto timeR = makeAccessor(root, buffers, smp["input"].asInt(-1), sparseStorage);
                        const auto valR  = makeAccessor(root, buffers, smp["output"].asInt(-1), sparseStorage);
                        if (!timeR.valid() || !valR.valid()) continue;

                        const bool isCubic = (smp["interpolation"].asString() == "CUBICSPLINE");
                        auto& track = tracksByBone[bit->second];
                        track.boneIndex = bit->second;

                        for (usize k = 0; k < timeR.count; ++k)
                        {
                            const usize valIdx = isCubic ? (k * 3u + 1u) : k;
                            if (valIdx >= valR.count) break;

                            const f32 t = timeR.readFloat(k, 0);
                            if (!std::isfinite(t)) continue;
                            clip->duration = (std::max)(clip->duration, t);

                            if (pathStr == "translation" && valR.numComps >= 3)
                            {
                                const Vec3 tv{ valR.readFloat(valIdx, 0), valR.readFloat(valIdx, 1), -valR.readFloat(valIdx, 2) };
                                if (std::isfinite(tv.x) && std::isfinite(tv.y) && std::isfinite(tv.z))
                                    track.positions.push_back({ t, tv });
                            }
                            else if (pathStr == "rotation" && valR.numComps >= 4)
                            {
                                const Quat rq{ -valR.readFloat(valIdx, 0), -valR.readFloat(valIdx, 1), valR.readFloat(valIdx, 2), valR.readFloat(valIdx, 3) };
                                const f32 rqLenSq = rq.x * rq.x + rq.y * rq.y + rq.z * rq.z + rq.w * rq.w;
                                if (std::isfinite(rqLenSq) && rqLenSq > 1e-8f)
                                    track.rotations.push_back({ t, rq.normalized() });
                            }
                            else if (pathStr == "scale" && valR.numComps >= 3)
                            {
                                const Vec3 sv{ valR.readFloat(valIdx, 0), valR.readFloat(valIdx, 1), valR.readFloat(valIdx, 2) };
                                if (std::isfinite(sv.x) && std::isfinite(sv.y) && std::isfinite(sv.z))
                                    track.scales.push_back({ t, sv });
                            }
                        }
                    }
                    for (auto& [bid, tr] : tracksByBone) clip->tracks.push_back(std::move(tr));
                    if (clip->duration > 0.0f && !clip->tracks.empty())
                    {
                        if (sk.defaultClipName.empty()) sk.defaultClipName = clip->name;
                        result.animationClipNames.push_back(clip->name);
                        assets.registerAnimationClip(std::move(clip));
                    }
                }
            }
        }

        for (usize i = 0; i < result.meshes.size(); ++i)
        {
            const i32 sIdx = meshBoundSkin[i];
            if (sIdx >= 0 && static_cast<usize>(sIdx) < skins.size())
            {
                const auto& sk = skins[static_cast<usize>(sIdx)];
                if (sk.handle.isValid())
                {
                    result.meshes[i].skeleton        = sk.handle;
                    result.meshes[i].skeletonName    = sk.name;
                    result.meshes[i].defaultClipName = sk.defaultClipName;
                }
            }
        }

        if (result.meshes.empty())
            return std::unexpected("glTF file contained no renderable mesh primitives: " + filePath);

        ACH_LOG_INFO("Assets", "Imported glTF/GLB '{}' ({} meshes, {} materials, {} anim clips).",
            stem, result.meshes.size(), matHandles.size(), result.animationClipNames.size());
        return result;
    }
}
