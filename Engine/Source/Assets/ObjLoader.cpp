#include <Acheron/Assets/ObjLoader.h>
#include <Acheron/Assets/AssetManager.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/RHI/D3D12Texture.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <unordered_map>

namespace acheron
{
    namespace
    {
        std::atomic<u32> g_objImportSeq{ 1u };

        struct ObjKey
        {
            i32 v{ -1 }, vt{ -1 }, vn{ -1 };
            bool operator==(const ObjKey&) const = default;
        };

        struct ObjKeyHash
        {
            usize operator()(const ObjKey& k) const noexcept
            {
                usize h = std::hash<i32>{}(k.v);
                h ^= std::hash<i32>{}(k.vt) + 0x9e3779b9 + (h << 6) + (h >> 2);
                h ^= std::hash<i32>{}(k.vn) + 0x9e3779b9 + (h << 6) + (h >> 2);
                return h;
            }
        };

        bool parseIntSafe(std::string_view sv, i32& outVal) noexcept
        {
            if (sv.empty()) return false;
            const char* first = sv.data();
            const char* last  = sv.data() + sv.size();
            auto res = std::from_chars(first, last, outVal);
            return res.ec == std::errc{};
        }

        i32 resolveObjIndex(i32 raw, usize count) noexcept
        {
            if (raw > 0) return (static_cast<usize>(raw - 1) < count) ? (raw - 1) : -1;
            if (raw < 0)
            {
                const i32 idx = static_cast<i32>(count) + raw;
                return (idx >= 0 && static_cast<usize>(idx) < count) ? idx : -1;
            }
            return -1;
        }

        std::string trimLine(std::string s)
        {
            while (!s.empty() && (s.back() == '\r' || s.back() == ' ' || s.back() == '\t')) s.pop_back();
            usize start = 0;
            while (start < s.size() && (s[start] == ' ' || s[start] == '\t')) ++start;
            return (start > 0) ? s.substr(start) : s;
        }

        std::string sanitizeObjName(std::string s, std::string_view fallback)
        {
            if (s.empty()) return std::string(fallback);
            for (char& ch : s)
            {
                const unsigned char uc = static_cast<unsigned char>(ch);
                if (uc <= 32 || ch == '"' || ch == '\\') ch = '_';
            }
            return s;
        }

        std::string chooseUniqueObjStem(const std::string& rawStem, const AssetManager& assets)
        {
            auto nameUsed = [&](const std::string& candidate) -> bool {
                const std::string p = candidate + "_";
                for (const auto& n : assets.listMeshNames())
                    if (n == candidate || n.rfind(p, 0) == 0) return true;
                for (const auto& n : assets.listMaterialNames())
                    if (n.rfind(p, 0) == 0) return true;
                for (const auto& n : assets.listTextureNames())
                    if (n.rfind(p, 0) == 0) return true;
                return false;
            };
            if (!nameUsed(rawStem)) return rawStem;
            for (u32 i = 0; i < 1000u; ++i)
            {
                const std::string c = rawStem + "_" + std::to_string(g_objImportSeq.fetch_add(1u));
                if (!nameUsed(c)) return c;
            }
            return rawStem + "_" + std::to_string(g_objImportSeq.fetch_add(1u));
        }

        MaterialHandle getOrCreateObjDefaultMaterial(AssetManager& assets, std::string& outName)
        {
            outName = "ImportedDefaultMat";
            if (const MaterialHandle h = assets.findMaterial(outName); h.isValid())
                return h;

            Material def{};
            def.name                     = outName;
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
            return assets.createMaterial(std::move(def));
        }

        std::filesystem::path resolveObjTexturePath(
            const std::filesystem::path& mtlDir,
            const std::filesystem::path& objDir,
            std::string rawTexPath)
        {
            namespace fs = std::filesystem;
            for (char& ch : rawTexPath)
            {
                if (ch == '\\') ch = '/';
            }
            const fs::path rel(rawTexPath);
            const fs::path leaf = rel.filename();
            const std::array<fs::path, 6> candidates = {
                mtlDir / rel,
                objDir / rel,
                mtlDir / leaf,
                objDir / leaf,
                objDir / "textures" / leaf,
                objDir / "Textures" / leaf
            };
            for (const auto& c : candidates)
            {
                std::error_code ec;
                if (!c.empty() && fs::exists(c, ec) && fs::is_regular_file(c, ec))
                    return c;
            }
            return mtlDir / rel;
        }

        std::string extractMtlTextureArg(const std::string& restOfLine, f32* outBumpScale = nullptr)
        {
            std::istringstream ls(restOfLine);
            std::vector<std::string> tokens;
            std::string tok;
            while (ls >> tok) tokens.push_back(std::move(tok));
            if (tokens.empty()) return {};

            usize i = 0;
            while (i < tokens.size() && !tokens[i].empty() && tokens[i][0] == '-')
            {
                const std::string& opt = tokens[i];
                usize skip = 1;
                if (opt == "-bm" || opt == "-boost" || opt == "-texres" || opt == "-imfchan")
                {
                    if (opt == "-bm" && outBumpScale && i + 1 < tokens.size())
                    {
                        try { *outBumpScale = std::stof(tokens[i + 1]); } catch (...) {}
                    }
                    skip = 2;
                }
                else if (opt == "-blendu" || opt == "-blendv" || opt == "-clamp" || opt == "-cc")
                {
                    skip = 2;
                }
                else if (opt == "-mm")
                {
                    skip = 3;
                }
                else if (opt == "-o" || opt == "-s" || opt == "-t")
                {
                    skip = 1;
                    for (usize k = 1; k <= 3 && i + k < tokens.size(); ++k)
                    {
                        const std::string& arg = tokens[i + k];
                        const bool looksNum = !arg.empty() &&
                            (std::isdigit(static_cast<unsigned char>(arg[0])) || arg[0] == '-' || arg[0] == '+' || arg[0] == '.');
                        if (looksNum) ++skip;
                        else break;
                    }
                }
                i += skip;
            }
            if (i >= tokens.size()) return {};
            std::string joined = tokens[i];
            for (usize k = i + 1; k < tokens.size(); ++k)
                joined += " " + tokens[k];
            return joined;
        }

        struct ParsedMtlEntry
        {
            std::string name;
            Vec3 kdSrgb{ 0.82f, 0.82f, 0.82f };
            bool hasKd{ false };
            Vec3 keSrgb{ 0.0f, 0.0f, 0.0f };
            bool hasKe{ false };
            f32 alpha{ 1.0f };
            f32 roughness{ 0.55f };
            f32 metallic{ 0.0f };
            bool hasPr{ false };
            std::string mapKd;
            std::string mapBump;
            f32 bumpScale{ 1.0f };
            std::string mapRoughness;
            std::string mapMetallic;
            std::string mapKs;
            std::filesystem::path mtlDir;
        };

        void parseMtlFile(
            const std::filesystem::path& mtlPath,
            std::unordered_map<std::string, ParsedMtlEntry>& outMtls)
        {
            std::ifstream f(mtlPath);
            if (!f.is_open()) return;
            const std::filesystem::path mtlDir = mtlPath.parent_path();

            ParsedMtlEntry* cur = nullptr;
            std::string line;
            while (std::getline(f, line))
            {
                line = trimLine(std::move(line));
                if (line.empty() || line[0] == '#') continue;

                std::istringstream ls(line);
                std::string tag;
                ls >> tag;
                std::string lowTag = tag;
                std::transform(lowTag.begin(), lowTag.end(), lowTag.begin(),
                    [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

                auto readRest = [&]() -> std::string {
                    std::string rest;
                    std::getline(ls, rest);
                    return trimLine(std::move(rest));
                };

                if (lowTag == "newmtl")
                {
                    const std::string matName = readRest();
                    if (!matName.empty())
                    {
                        cur = &outMtls[matName];
                        cur->name   = matName;
                        cur->mtlDir = mtlDir;
                    }
                    continue;
                }
                if (!cur) continue;

                if (lowTag == "kd")
                {
                    Vec3 c{};
                    if (ls >> c.x >> c.y >> c.z)
                    {
                        cur->kdSrgb = { std::clamp(c.x, 0.0f, 1.0f), std::clamp(c.y, 0.0f, 1.0f), std::clamp(c.z, 0.0f, 1.0f) };
                        cur->hasKd  = true;
                    }
                }
                else if (lowTag == "ke")
                {
                    Vec3 e{};
                    if (ls >> e.x >> e.y >> e.z)
                    {
                        cur->keSrgb = { (std::max)(e.x, 0.0f), (std::max)(e.y, 0.0f), (std::max)(e.z, 0.0f) };
                        cur->hasKe  = true;
                    }
                }
                else if (lowTag == "d")
                {
                    f32 d = 1.0f;
                    if (ls >> d) cur->alpha = std::clamp(d, 0.0f, 1.0f);
                }
                else if (lowTag == "tr")
                {
                    f32 tr = 0.0f;
                    if (ls >> tr) cur->alpha = std::clamp(1.0f - tr, 0.0f, 1.0f);
                }
                else if (lowTag == "ns" && !cur->hasPr)
                {
                    f32 ns = 32.0f;
                    if (ls >> ns)
                        cur->roughness = std::clamp(std::sqrt(2.0f / (std::max(ns, 0.0f) + 2.0f)), 0.08f, 1.0f);
                }
                else if (lowTag == "pr")
                {
                    f32 pr = 0.55f;
                    if (ls >> pr) { cur->roughness = std::clamp(pr, 0.04f, 1.0f); cur->hasPr = true; }
                }
                else if (lowTag == "pm")
                {
                    f32 pm = 0.0f;
                    if (ls >> pm) cur->metallic = std::clamp(pm, 0.0f, 1.0f);
                }
                else if (lowTag == "map_kd")
                {
                    cur->mapKd = extractMtlTextureArg(readRest());
                }
                else if (lowTag == "map_bump" || lowTag == "bump" || lowTag == "norm")
                {
                    f32 bm = cur->bumpScale;
                    const std::string p = extractMtlTextureArg(readRest(), &bm);
                    if (!p.empty()) { cur->mapBump = p; cur->bumpScale = std::clamp(bm, 0.1f, 4.0f); }
                }
                else if (lowTag == "map_pr" || lowTag == "map_ns")
                {
                    const std::string p = extractMtlTextureArg(readRest());
                    if (!p.empty() && cur->mapRoughness.empty()) cur->mapRoughness = p;
                }
                else if (lowTag == "map_pm")
                {
                    const std::string p = extractMtlTextureArg(readRest());
                    if (!p.empty()) cur->mapMetallic = p;
                }
                else if (lowTag == "map_ks")
                {
                    const std::string p = extractMtlTextureArg(readRest());
                    if (!p.empty()) cur->mapKs = p;
                }
            }
        }

        struct ObjTri
        {
            u32 i0, i1, i2;
            u32 matBucket;
        };

        struct ParsedObjGeometry
        {
            std::vector<Vertex> vertices;
            std::vector<ObjTri> triangles;
            std::vector<std::string> materialBucketNames;
            std::vector<std::string> mtlLibs;
            bool hasNormals{ false };
        };

        bool parseObjStream(std::istream& stream, ParsedObjGeometry& out)
        {
            std::vector<Vec3> positions;
            std::vector<Vec2> uvs;
            std::vector<Vec3> normals;
            std::unordered_map<ObjKey, u32, ObjKeyHash> cache;

            std::unordered_map<std::string, u32> bucketLookup;
            auto getBucket = [&](const std::string& matName) -> u32 {
                if (auto it = bucketLookup.find(matName); it != bucketLookup.end()) return it->second;
                const u32 idx = static_cast<u32>(out.materialBucketNames.size());
                out.materialBucketNames.push_back(matName);
                bucketLookup[matName] = idx;
                return idx;
            };
            u32 curBucket = getBucket("");

            std::string line;
            while (std::getline(stream, line))
            {
                line = trimLine(std::move(line));
                if (line.empty() || line[0] == '#') continue;

                std::istringstream ls(line);
                std::string tag;
                ls >> tag;

                if (tag == "v")
                {
                    Vec3 p{};
                    if (ls >> p.x >> p.y >> p.z)
                    {
                        if (std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z))
                            positions.push_back({ p.x, p.y, -p.z }); // RH -> LH Z flip
                        else
                            positions.push_back({ 0.0f, 0.0f, 0.0f });
                    }
                }
                else if (tag == "vt")
                {
                    Vec2 uv{};
                    if (ls >> uv.x >> uv.y)
                    {
                        if (std::isfinite(uv.x) && std::isfinite(uv.y))
                            uvs.push_back({ uv.x, 1.0f - uv.y });
                        else
                            uvs.push_back({ 0.0f, 0.0f });
                    }
                }
                else if (tag == "vn")
                {
                    Vec3 n{};
                    if (ls >> n.x >> n.y >> n.z)
                    {
                        const Vec3 lh{ n.x, n.y, -n.z };
                        if (std::isfinite(lh.x) && std::isfinite(lh.y) && std::isfinite(lh.z) && lh.lengthSq() > 1e-8f)
                            normals.push_back(lh.normalized());
                        else
                            normals.push_back(Vec3::unitY());
                    }
                }
                else if (tag == "mtllib")
                {
                    std::string rest;
                    std::getline(ls, rest);
                    rest = trimLine(std::move(rest));
                    if (!rest.empty()) out.mtlLibs.push_back(rest);
                }
                else if (tag == "usemtl")
                {
                    std::string rest;
                    std::getline(ls, rest);
                    curBucket = getBucket(trimLine(std::move(rest)));
                }
                else if (tag == "f")
                {
                    std::vector<ObjKey> face;
                    std::string tok;
                    while (ls >> tok)
                    {
                        ObjKey k{};
                        i32 rawInt = 0;
                        const usize s1 = tok.find('/');
                        if (s1 == std::string::npos)
                        {
                            if (parseIntSafe(tok, rawInt))
                                k.v = resolveObjIndex(rawInt, positions.size());
                        }
                        else
                        {
                            if (parseIntSafe(std::string_view(tok).substr(0, s1), rawInt))
                                k.v = resolveObjIndex(rawInt, positions.size());
                            const usize s2 = tok.find('/', s1 + 1);
                            if (s2 == std::string::npos)
                            {
                                if (s1 + 1 < tok.size() && parseIntSafe(std::string_view(tok).substr(s1 + 1), rawInt))
                                    k.vt = resolveObjIndex(rawInt, uvs.size());
                            }
                            else
                            {
                                if (s2 > s1 + 1 && parseIntSafe(std::string_view(tok).substr(s1 + 1, s2 - s1 - 1), rawInt))
                                    k.vt = resolveObjIndex(rawInt, uvs.size());
                                if (s2 + 1 < tok.size() && parseIntSafe(std::string_view(tok).substr(s2 + 1), rawInt))
                                    k.vn = resolveObjIndex(rawInt, normals.size());
                            }
                        }
                        face.push_back(k);
                    }

                    auto getOrCreateVert = [&](const ObjKey& k) -> u32 {
                        auto it = cache.find(k);
                        if (it != cache.end()) return it->second;

                        Vertex v{};
                        v.position = positions[static_cast<usize>(k.v)];
                        if (k.vt >= 0 && static_cast<usize>(k.vt) < uvs.size())
                            v.texCoord = uvs[static_cast<usize>(k.vt)];
                        if (k.vn >= 0 && static_cast<usize>(k.vn) < normals.size())
                            v.normal = normals[static_cast<usize>(k.vn)];

                        const u32 newIdx = static_cast<u32>(out.vertices.size());
                        out.vertices.push_back(v);
                        cache.emplace(k, newIdx);
                        return newIdx;
                    };

                    // Triangulate polygon fan; flip winding (0, i+1, i) to match RH->LH Z-flip (CW front face)
                    for (usize i = 1; i + 1 < face.size(); ++i)
                    {
                        const ObjKey& k0 = face[0];
                        const ObjKey& k1 = face[i + 1];
                        const ObjKey& k2 = face[i];
                        if (k0.v < 0 || k1.v < 0 || k2.v < 0) continue;

                        const u32 idx0 = getOrCreateVert(k0);
                        const u32 idx1 = getOrCreateVert(k1);
                        const u32 idx2 = getOrCreateVert(k2);
                        if (idx0 == idx1 || idx1 == idx2 || idx0 == idx2) continue;

                        out.triangles.push_back(ObjTri{ idx0, idx1, idx2, curBucket });
                    }
                }
            }

            out.hasNormals = !normals.empty();
            return !out.vertices.empty() && !out.triangles.empty();
        }
    }

    Result<std::unique_ptr<Mesh>> ObjLoader::loadFromFile(const std::string& filePath)
    {
        std::ifstream f(filePath);
        if (!f.is_open())
        {
            return std::unexpected("Cannot open OBJ file: " + filePath);
        }
        std::stringstream ss;
        ss << f.rdbuf();
        const std::string stem = std::filesystem::path(filePath).stem().string();
        return loadFromString(ss.str(), stem.empty() ? "ImportedMesh" : stem);
    }

    Result<std::unique_ptr<Mesh>> ObjLoader::loadFromString(const std::string& objSource, const std::string& meshName)
    {
        std::istringstream stream(objSource);
        ParsedObjGeometry parsed;
        if (!parseObjStream(stream, parsed))
        {
            return std::unexpected("OBJ contained no valid geometry: " + meshName);
        }

        std::vector<u32> indices;
        indices.reserve(parsed.triangles.size() * 3u);
        for (const ObjTri& t : parsed.triangles)
        {
            indices.push_back(t.i0);
            indices.push_back(t.i1);
            indices.push_back(t.i2);
        }

        auto mesh = std::make_unique<Mesh>(meshName);
        mesh->setGeometry(std::move(parsed.vertices), std::move(indices));
        if (!parsed.hasNormals) mesh->calculateNormals();
        mesh->calculateTangents();

        ACH_LOG_INFO("Assets", "Loaded OBJ '{}' ({} verts, {} tris).",
            meshName, mesh->vertexCount(), mesh->indexCount() / 3);
        return mesh;
    }

    Result<ObjImportResult> ObjLoader::importFile(const std::string& filePath, AssetManager& assets)
    {
        namespace fs = std::filesystem;
        std::ifstream f(filePath);
        if (!f.is_open())
            return std::unexpected("Cannot open OBJ file: " + filePath);

        const fs::path objPath(filePath);
        const fs::path objDir = objPath.parent_path();
        const std::string rawStem = sanitizeObjName(objPath.stem().string(), "ImportedObj");
        const std::string stem = chooseUniqueObjStem(rawStem, assets);

        ParsedObjGeometry parsed;
        if (!parseObjStream(f, parsed))
            return std::unexpected("OBJ contained no valid geometry: " + filePath);

        // Load all referenced .mtl files (and fallback to <stem>.mtl beside the OBJ if omitted)
        std::unordered_map<std::string, ParsedMtlEntry> mtlMap;
        for (const std::string& lib : parsed.mtlLibs)
        {
            const fs::path mtlPath = resolveObjTexturePath(objDir, objDir, lib);
            parseMtlFile(mtlPath, mtlMap);
        }
        if (parsed.mtlLibs.empty() && !rawStem.empty())
        {
            const fs::path guessMtl = objDir / (rawStem + ".mtl");
            std::error_code ec;
            if (fs::exists(guessMtl, ec)) parseMtlFile(guessMtl, mtlMap);
        }

        std::unordered_map<std::string, TextureHandle> loadedTexCache;
        auto loadMtlTexture = [&](const fs::path& mtlDir, const std::string& rawTex, bool srgb) -> TextureHandle {
            if (rawTex.empty()) return {};
            const fs::path fullPath = resolveObjTexturePath(mtlDir, objDir, rawTex);
            const std::string cacheKey = fullPath.string() + (srgb ? "|sRGB" : "|Lin");
            if (auto it = loadedTexCache.find(cacheKey); it != loadedTexCache.end())
                return it->second;

            u32 w = 0, h = 0;
            auto px = rhi::GpuTexture::decodeFileWIC(fullPath.string(), w, h);
            if (!px)
            {
                ACH_LOG_WARN("Assets", "OBJ failed to load texture '{}': {}", fullPath.string(), px.error());
                return {};
            }
            const std::string texName = stem + "_Tex_" + std::to_string(loadedTexCache.size());
            const TextureHandle th = assets.createTextureFromRGBA8(texName, w, h, px->data(), srgb);
            if (th.isValid()) loadedTexCache[cacheKey] = th;
            return th;
        };

        auto packObjMrTexture = [&](const ParsedMtlEntry& me, f32 fallbackRough, f32 fallbackMetal) -> TextureHandle {
            if (me.mapRoughness.empty() && me.mapMetallic.empty() && me.mapKs.empty())
                return {};

            const std::string& rPathRaw = !me.mapRoughness.empty() ? me.mapRoughness : me.mapKs;
            const std::string& mPathRaw = me.mapMetallic;

            std::vector<u8> rPix, mPix;
            u32 rw = 0, rh = 0, mw = 0, mh = 0;
            bool hasR = false, hasM = false;
            if (!rPathRaw.empty())
            {
                const fs::path rp = resolveObjTexturePath(me.mtlDir, objDir, rPathRaw);
                if (auto dec = rhi::GpuTexture::decodeFileWIC(rp.string(), rw, rh))
                {
                    rPix = std::move(*dec);
                    hasR = true;
                }
            }
            if (!mPathRaw.empty())
            {
                const fs::path mp = resolveObjTexturePath(me.mtlDir, objDir, mPathRaw);
                if (auto dec = rhi::GpuTexture::decodeFileWIC(mp.string(), mw, mh))
                {
                    mPix = std::move(*dec);
                    hasM = true;
                }
            }
            if (!hasR && !hasM) return {};

            const u32 w = hasR ? rw : mw;
            const u32 h = hasR ? rh : mh;
            const usize pxCount = static_cast<usize>(w) * h;
            std::vector<u8> out(pxCount * 4u, 255u);
            const u8 defR = static_cast<u8>(std::clamp(static_cast<i32>(std::round(fallbackRough * 255.0f)), 10, 255));
            const u8 defM = static_cast<u8>(std::clamp(static_cast<i32>(std::round(fallbackMetal * 255.0f)), 0, 255));
            const bool invertGloss = me.mapRoughness.empty() && !me.mapKs.empty();

            for (u32 y = 0; y < h; ++y)
            {
                for (u32 x = 0; x < w; ++x)
                {
                    u8 rByte = defR;
                    if (hasR)
                    {
                        const u32 sx = (rw == w) ? x : (x * rw) / w;
                        const u32 sy = (rh == h) ? y : (y * rh) / h;
                        const u8 rawVal = rPix[(static_cast<usize>(sy) * rw + sx) * 4u + 1u];
                        rByte = invertGloss ? static_cast<u8>(255u - rawVal) : rawVal;
                    }
                    u8 mByte = defM;
                    if (hasM)
                    {
                        const u32 sx = (mw == w) ? x : (x * mw) / w;
                        const u32 sy = (mh == h) ? y : (y * mh) / h;
                        mByte = mPix[(static_cast<usize>(sy) * mw + sx) * 4u + 0u];
                    }
                    const usize dst = (static_cast<usize>(y) * w + x) * 4u;
                    out[dst + 0] = 255u; // AO
                    out[dst + 1] = rByte;
                    out[dst + 2] = mByte;
                    out[dst + 3] = 255u;
                }
            }
            const std::string texName = stem + "_MR_" + sanitizeObjName(me.name, "Mat");
            return assets.createTextureFromRGBA8(texName, w, h, out.data(), false);
        };

        std::string defaultMatName;
        const MaterialHandle defaultMatH = getOrCreateObjDefaultMaterial(assets, defaultMatName);

        std::unordered_map<std::string, std::pair<MaterialHandle, std::string>> resolvedMats;
        auto resolveBucketMaterial = [&](const std::string& rawMatName) -> std::pair<MaterialHandle, std::string> {
            if (rawMatName.empty()) return { defaultMatH, defaultMatName };
            if (auto it = resolvedMats.find(rawMatName); it != resolvedMats.end()) return it->second;

            auto mIt = mtlMap.find(rawMatName);
            if (mIt == mtlMap.end())
            {
                resolvedMats[rawMatName] = { defaultMatH, defaultMatName };
                return { defaultMatH, defaultMatName };
            }

            const ParsedMtlEntry& me = mIt->second;
            Material mat{};
            mat.name         = stem + "_" + sanitizeObjName(rawMatName, "Mat");
            mat.shadingModel = ShadingModel::DefaultLit;
            mat.metallic     = me.metallic;
            mat.roughness    = me.roughness;
            mat.ao           = 1.0f;

            if (!me.mapKd.empty())
            {
                const TextureHandle th = loadMtlTexture(me.mtlDir, me.mapKd, true);
                if (th.isValid())
                {
                    mat.albedoTexture = th;
                    mat.albedoTexName = mat.name + "_Albedo";
                }
            }
            // Convert sRGB Kd -> linear; avoid near-black tint when Kd is authored as (0,0,0) alongside map_Kd
            const bool kdNearZero = (me.kdSrgb.x + me.kdSrgb.y + me.kdSrgb.z) < 1e-3f;
            const Vec3 linKd = (mat.albedoTexture.isValid() && (!me.hasKd || kdNearZero))
                ? Vec3{ 1.0f, 1.0f, 1.0f }
                : Vec3{
                    std::pow(me.kdSrgb.x, 2.2f),
                    std::pow(me.kdSrgb.y, 2.2f),
                    std::pow(me.kdSrgb.z, 2.2f)
                };
            mat.baseColor = { linKd.x, linKd.y, linKd.z, me.alpha };

            if (me.hasKe && me.keSrgb.lengthSq() > 1e-5f)
            {
                mat.emissiveColor    = { std::pow(me.keSrgb.x, 2.2f), std::pow(me.keSrgb.y, 2.2f), std::pow(me.keSrgb.z, 2.2f) };
                mat.emissiveStrength = 1.0f;
            }

            if (!me.mapBump.empty())
            {
                const TextureHandle nh = loadMtlTexture(me.mtlDir, me.mapBump, false);
                if (nh.isValid())
                {
                    mat.normalTexture  = nh;
                    mat.normalTexName  = mat.name + "_Normal";
                    mat.normalStrength = me.bumpScale;
                }
            }

            const TextureHandle mrH = packObjMrTexture(me, me.roughness, me.metallic);
            if (mrH.isValid())
            {
                mat.metallicRoughnessTexture = mrH;
                mat.mrTexName                = mat.name + "_MR";
                if (!me.mapRoughness.empty() || !me.mapKs.empty()) mat.roughness = 1.0f;
                if (!me.mapMetallic.empty()) mat.metallic = 1.0f;
            }

            const std::string matNameCopy = mat.name;
            const MaterialHandle mh = assets.createMaterial(std::move(mat));
            resolvedMats[rawMatName] = { mh, matNameCopy };
            return { mh, matNameCopy };
        };

        // Group triangles by material bucket so each material forms its own SubMesh
        const usize numBuckets = parsed.materialBucketNames.size();
        std::vector<std::vector<u32>> bucketIndices(numBuckets);
        for (const ObjTri& t : parsed.triangles)
        {
            const u32 b = (t.matBucket < numBuckets) ? t.matBucket : 0u;
            bucketIndices[b].push_back(t.i0);
            bucketIndices[b].push_back(t.i1);
            bucketIndices[b].push_back(t.i2);
        }

        std::vector<u32> orderedIndices;
        orderedIndices.reserve(parsed.triangles.size() * 3u);
        std::vector<SubMesh> subMeshes;
        MaterialHandle primaryMat = defaultMatH;
        std::string primaryMatName = defaultMatName;
        std::vector<std::string> usedMatNames;

        for (usize b = 0; b < numBuckets; ++b)
        {
            if (bucketIndices[b].empty()) continue;
            const auto [mh, mn] = resolveBucketMaterial(parsed.materialBucketNames[b]);
            if (subMeshes.empty())
            {
                primaryMat     = mh;
                primaryMatName = mn;
            }
            if (std::find(usedMatNames.begin(), usedMatNames.end(), mn) == usedMatNames.end())
                usedMatNames.push_back(mn);

            const u32 iStart = static_cast<u32>(orderedIndices.size());
            const u32 iCount = static_cast<u32>(bucketIndices[b].size());
            orderedIndices.insert(orderedIndices.end(), bucketIndices[b].begin(), bucketIndices[b].end());

            AABB smBox{};
            for (u32 idx : bucketIndices[b])
            {
                if (idx < parsed.vertices.size()) smBox.expand(parsed.vertices[idx].position);
            }
            subMeshes.push_back(SubMesh{
                .name                = stem + "_Sub_" + std::to_string(subMeshes.size()),
                .indexStart          = iStart,
                .indexCount          = iCount,
                .materialSlot        = static_cast<u32>(subMeshes.size()),
                .defaultMaterialName = mn,
                .bounds              = smBox
            });
        }

        auto mesh = std::make_unique<Mesh>(stem);
        mesh->setGeometry(std::move(parsed.vertices), std::move(orderedIndices));
        if (!parsed.hasNormals) mesh->calculateNormals();
        mesh->calculateTangents();
        mesh->clearSubMeshes();
        for (auto& sm : subMeshes) mesh->addSubMesh(std::move(sm));
        mesh->calculateBounds();

        const MeshHandle meshHandle = assets.registerMesh(std::move(mesh));

        ACH_LOG_INFO("Assets", "Imported OBJ '{}' ({} submeshes, {} materials).",
            stem, subMeshes.size(), usedMatNames.size());

        return ObjImportResult{
            .mesh                = meshHandle,
            .primaryMaterial     = primaryMat,
            .meshName            = stem,
            .primaryMaterialName = primaryMatName,
            .materialNames       = std::move(usedMatNames)
        };
    }
}
