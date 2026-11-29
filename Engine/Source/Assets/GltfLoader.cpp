#include <Acheron/Assets/GltfLoader.h>
#include <Acheron/Assets/AssetManager.h>
#include <Acheron/Core/Json.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/RHI/D3D12Texture.h>
#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <unordered_map>

namespace acheron
{
    namespace
    {
        std::vector<u8> readBinaryFile(const std::filesystem::path& p)
        {
            std::ifstream f(p, std::ios::binary);
            if (!f.is_open()) return {};
            return { std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>() };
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

            bool valid() const noexcept { return base != nullptr && count > 0; }

            f32 readFloat(usize elem, u32 comp) const noexcept
            {
                const u8* p = base + elem * stride + static_cast<usize>(comp) * componentByteSize(compType);
                switch (compType)
                {
                    case 5126: { f32 v; std::memcpy(&v, p, 4); return v; }
                    case 5121: return static_cast<f32>(*p) / 255.0f;
                    case 5123: { u16 v; std::memcpy(&v, p, 2); return static_cast<f32>(v) / 65535.0f; }
                    case 5120: return static_cast<f32>(*reinterpret_cast<const i8*>(p)) / 127.0f;
                    case 5122: { i16 v; std::memcpy(&v, p, 2); return static_cast<f32>(v) / 32767.0f; }
                    default: return 0.0f;
                }
            }

            u32 readUint(usize elem, u32 comp = 0) const noexcept
            {
                const u8* p = base + elem * stride + static_cast<usize>(comp) * componentByteSize(compType);
                switch (compType)
                {
                    case 5121: return *p;
                    case 5123: { u16 v; std::memcpy(&v, p, 2); return v; }
                    case 5125: { u32 v; std::memcpy(&v, p, 4); return v; }
                    default: return 0;
                }
            }
        };

        AccessorReader makeAccessor(
            const JsonValue& root,
            const std::vector<std::vector<u8>>& buffers,
            i32 accessorIndex)
        {
            AccessorReader r{};
            const auto& accessors = root["accessors"];
            const auto& views     = root["bufferViews"];
            if (accessorIndex < 0 || static_cast<usize>(accessorIndex) >= accessors.size()) return r;

            const auto& acc = accessors[static_cast<usize>(accessorIndex)];
            const i32 bvIdx = acc["bufferView"].asInt(-1);
            if (bvIdx < 0 || static_cast<usize>(bvIdx) >= views.size()) return r;

            const auto& bv = views[static_cast<usize>(bvIdx)];
            const i32 bufIdx = bv["buffer"].asInt(0);
            if (bufIdx < 0 || static_cast<usize>(bufIdx) >= buffers.size()) return r;

            r.count    = acc["count"].asUint(0);
            r.compType = acc["componentType"].asInt(5126);
            r.numComps = typeComponentCount(acc["type"].asString());

            const usize elemSize = static_cast<usize>(r.numComps) * componentByteSize(r.compType);
            r.stride = bv["byteStride"].asUint(static_cast<u32>(elemSize));
            const usize offset = bv["byteOffset"].asUint(0) + acc["byteOffset"].asUint(0);
            if (offset + (r.count > 0 ? (r.count - 1) * r.stride + elemSize : 0) > buffers[static_cast<usize>(bufIdx)].size())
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
        const std::string stem = path.stem().string().empty() ? "GltfAsset" : path.stem().string();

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

        // Load all buffers (GLB chunk, data URI, or external .bin)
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
                buffers[i] = readBinaryFile(baseDir / uri);
            }
        }

        // Helper to load a glTF texture index into Acheron's bindless texture heap
        std::unordered_map<i32, std::pair<TextureHandle, std::string>> loadedTextures;
        auto resolveGltfTexture = [&](i32 texIdx, bool srgb) -> std::pair<TextureHandle, std::string> {
            if (texIdx < 0) return { {}, "" };
            const i32 cacheKey = texIdx * 2 + (srgb ? 1 : 0);
            if (auto it = loadedTextures.find(cacheKey); it != loadedTextures.end()) return it->second;

            const auto& jTexs = root["textures"];
            const auto& jImgs = root["images"];
            if (static_cast<usize>(texIdx) >= jTexs.size()) return { {}, "" };
            const i32 imgIdx = jTexs[static_cast<usize>(texIdx)]["source"].asInt(-1);
            if (imgIdx < 0 || static_cast<usize>(imgIdx) >= jImgs.size()) return { {}, "" };

            const auto& img = jImgs[static_cast<usize>(imgIdx)];
            const std::string texName = stem + "_Tex_" + std::to_string(imgIdx);
            const std::string& uri = img["uri"].asString();

            Result<TextureHandle> res = std::unexpected("No image source");
            if (!uri.empty())
            {
                if (uri.rfind("data:", 0) == 0)
                {
                    const usize comma = uri.find(',');
                    if (comma != std::string::npos)
                    {
                        const auto bytes = decodeBase64(std::string_view(uri).substr(comma + 1));
                        res = assets.loadTextureFromMemory(texName, bytes.data(), bytes.size(), srgb);
                    }
                }
                else
                {
                    res = assets.loadTextureFromFile((baseDir / uri).string(), srgb);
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
                        res = assets.loadTextureFromMemory(texName, buffers[static_cast<usize>(bIdx)].data() + off, len, srgb);
                    }
                }
            }

            if (res)
            {
                loadedTextures[cacheKey] = { *res, texName };
                return { *res, texName };
            }
            return { {}, "" };
        };

        // Import Materials
        const auto& jMats = root["materials"];
        std::vector<std::pair<MaterialHandle, std::string>> matHandles;
        for (usize i = 0; i < jMats.size(); ++i)
        {
            const auto& jm = jMats[i];
            Material mat{};
            mat.name = jm["name"].asString().empty()
                ? (stem + "_Mat_" + std::to_string(i))
                : (stem + "_" + jm["name"].asString());

            const auto& pbr = jm["pbrMetallicRoughness"];
            if (pbr["baseColorFactor"].isArray() && pbr["baseColorFactor"].size() >= 4)
            {
                mat.baseColor = {
                    pbr["baseColorFactor"][0].asFloat(1.0f),
                    pbr["baseColorFactor"][1].asFloat(1.0f),
                    pbr["baseColorFactor"][2].asFloat(1.0f),
                    pbr["baseColorFactor"][3].asFloat(1.0f)
                };
            }
            mat.metallic  = pbr["metallicFactor"].asFloat(1.0f);
            mat.roughness = pbr["roughnessFactor"].asFloat(1.0f);

            if (pbr["baseColorTexture"].isObject())
            {
                auto [h, tn] = resolveGltfTexture(pbr["baseColorTexture"]["index"].asInt(-1), true);
                if (h.isValid()) { mat.albedoTexture = h; mat.albedoTexName = tn; }
            }
            if (pbr["metallicRoughnessTexture"].isObject())
            {
                auto [h, tn] = resolveGltfTexture(pbr["metallicRoughnessTexture"]["index"].asInt(-1), false);
                if (h.isValid()) { mat.metallicRoughnessTexture = h; mat.mrTexName = tn; }
            }
            if (jm["normalTexture"].isObject())
            {
                auto [h, tn] = resolveGltfTexture(jm["normalTexture"]["index"].asInt(-1), false);
                if (h.isValid()) { mat.normalTexture = h; mat.normalTexName = tn; }
            }
            if (jm["emissiveFactor"].isArray() && jm["emissiveFactor"].size() >= 3)
            {
                mat.emissiveColor = {
                    jm["emissiveFactor"][0].asFloat(0.0f),
                    jm["emissiveFactor"][1].asFloat(0.0f),
                    jm["emissiveFactor"][2].asFloat(0.0f)
                };
                if (mat.emissiveColor.lengthSq() > 1e-4f) mat.emissiveStrength = 2.0f;
            }

            const std::string nameCopy = mat.name;
            matHandles.emplace_back(assets.createMaterial(std::move(mat)), nameCopy);
        }

        GltfImportResult result{};
        result.assetName = stem;

        // Import Skeleton (first skin if present) + Node lookup for animations
        std::unordered_map<i32, u32> nodeToBone;
        const auto& jNodes = root["nodes"];
        const auto& jSkins = root["skins"];
        if (jSkins.isArray() && jSkins.size() > 0)
        {
            const auto& skin = jSkins[0];
            const auto& joints = skin["joints"];
            auto skel = std::make_unique<Skeleton>();
            skel->name = stem + "_Skeleton";

            // Build parent map from nodes[].children
            std::unordered_map<i32, i32> nodeParent;
            for (usize ni = 0; ni < jNodes.size(); ++ni)
            {
                const auto& ch = jNodes[ni]["children"];
                for (usize ci = 0; ci < ch.size(); ++ci)
                    nodeParent[ch[ci].asInt(-1)] = static_cast<i32>(ni);
            }

            const usize boneCount = (std::min)(joints.size(), usize{ kMaxBones });
            for (usize bi = 0; bi < boneCount; ++bi)
            {
                nodeToBone[joints[bi].asInt(-1)] = static_cast<u32>(bi);
            }

            const auto ibmReader = makeAccessor(root, buffers, skin["inverseBindMatrices"].asInt(-1));
            for (usize bi = 0; bi < boneCount; ++bi)
            {
                const i32 nodeIdx = joints[bi].asInt(-1);
                Bone b{};
                if (nodeIdx >= 0 && static_cast<usize>(nodeIdx) < jNodes.size())
                {
                    const auto& jn = jNodes[static_cast<usize>(nodeIdx)];
                    b.name = jn["name"].asString().empty() ? ("Bone_" + std::to_string(bi)) : jn["name"].asString();
                    if (jn["translation"].isArray() && jn["translation"].size() >= 3)
                        b.restPosition = { jn["translation"][0].asFloat(), jn["translation"][1].asFloat(), -jn["translation"][2].asFloat() };
                    if (jn["rotation"].isArray() && jn["rotation"].size() >= 4)
                        b.restRotation = Quat{ -jn["rotation"][0].asFloat(), -jn["rotation"][1].asFloat(), jn["rotation"][2].asFloat(), jn["rotation"][3].asFloat() }.normalized();
                    if (jn["scale"].isArray() && jn["scale"].size() >= 3)
                        b.restScale = { jn["scale"][0].asFloat(1), jn["scale"][1].asFloat(1), jn["scale"][2].asFloat(1) };
                }
                if (auto pit = nodeParent.find(nodeIdx); pit != nodeParent.end())
                {
                    if (auto bit = nodeToBone.find(pit->second); bit != nodeToBone.end())
                        b.parentIndex = static_cast<i32>(bit->second);
                }
                skel->bones.push_back(std::move(b));
            }
            skel->computeBindPoseMatrices();
            (void)ibmReader;
            result.skeletonName = skel->name;
            result.skeleton     = assets.registerSkeleton(std::move(skel));
        }

        // Import Animations (if skeleton exists)
        const auto& jAnims = root["animations"];
        if (result.skeleton.isValid() && jAnims.isArray())
        {
            for (usize ai = 0; ai < jAnims.size(); ++ai)
            {
                const auto& ja = jAnims[ai];
                auto clip = std::make_unique<AnimationClip>();
                clip->name = ja["name"].asString().empty()
                    ? (stem + "_Anim_" + std::to_string(ai))
                    : (stem + "_" + ja["name"].asString());
                clip->duration = 0.0f;
                clip->looping = true;

                std::unordered_map<u32, BoneTrack> tracksByBone;
                const auto& samplers = ja["samplers"];
                const auto& channels = ja["channels"];
                for (usize ci = 0; ci < channels.size(); ++ci)
                {
                    const auto& ch = channels[ci];
                    const i32 targetNode = ch["target"]["node"].asInt(-1);
                    const std::string& pathStr = ch["target"]["path"].asString();
                    auto bit = nodeToBone.find(targetNode);
                    if (bit == nodeToBone.end()) continue;

                    const i32 sIdx = ch["sampler"].asInt(-1);
                    if (sIdx < 0 || static_cast<usize>(sIdx) >= samplers.size()) continue;
                    const auto& smp = samplers[static_cast<usize>(sIdx)];

                    const auto timeR = makeAccessor(root, buffers, smp["input"].asInt(-1));
                    const auto valR  = makeAccessor(root, buffers, smp["output"].asInt(-1));
                    if (!timeR.valid() || !valR.valid()) continue;

                    auto& track = tracksByBone[bit->second];
                    track.boneIndex = bit->second;
                    const usize nKeys = (std::min)(timeR.count, valR.count);
                    for (usize k = 0; k < nKeys; ++k)
                    {
                        const f32 t = timeR.readFloat(k, 0);
                        clip->duration = (std::max)(clip->duration, t);
                        if (pathStr == "translation" && valR.numComps >= 3)
                            track.positions.push_back({ t, { valR.readFloat(k, 0), valR.readFloat(k, 1), -valR.readFloat(k, 2) } });
                        else if (pathStr == "rotation" && valR.numComps >= 4)
                            track.rotations.push_back({ t, Quat{ -valR.readFloat(k, 0), -valR.readFloat(k, 1), valR.readFloat(k, 2), valR.readFloat(k, 3) }.normalized() });
                        else if (pathStr == "scale" && valR.numComps >= 3)
                            track.scales.push_back({ t, { valR.readFloat(k, 0), valR.readFloat(k, 1), valR.readFloat(k, 2) } });
                    }
                }
                for (auto& [bid, tr] : tracksByBone) clip->tracks.push_back(std::move(tr));
                if (clip->duration > 0.0f && !clip->tracks.empty())
                {
                    result.animationClipNames.push_back(clip->name);
                    assets.registerAnimationClip(std::move(clip));
                }
            }
        }

        // Import Meshes (merge primitives into unified multi-material SubMeshes!)
        const auto& jMeshes = root["meshes"];
        for (usize mi = 0; mi < jMeshes.size(); ++mi)
        {
            const auto& jm = jMeshes[mi];
            const auto& prims = jm["primitives"];

            std::string mName = jm["name"].asString().empty()
                ? (stem + "_Mesh_" + std::to_string(mi))
                : (stem + "_" + jm["name"].asString());

            std::vector<Vertex> mergedVerts;
            std::vector<u32> mergedIndices;
            std::vector<SubMesh> subMeshes;
            std::vector<MorphTarget> mergedMorphs;
            MaterialHandle primaryMat = assets.findMaterial("BrushedSteel");
            std::string primaryMatName = "BrushedSteel";
            bool anySkinned = false;

            for (usize pi = 0; pi < prims.size(); ++pi)
            {
                const auto& pr = prims[pi];
                const auto& attrs = pr["attributes"];

                const auto posR = makeAccessor(root, buffers, attrs["POSITION"].asInt(-1));
                if (!posR.valid()) continue;

                const auto normR  = makeAccessor(root, buffers, attrs["NORMAL"].asInt(-1));
                const auto uvR    = makeAccessor(root, buffers, attrs["TEXCOORD_0"].asInt(-1));
                const auto colR   = makeAccessor(root, buffers, attrs["COLOR_0"].asInt(-1));
                const auto jntR   = makeAccessor(root, buffers, attrs["JOINTS_0"].asInt(-1));
                const auto wgtR   = makeAccessor(root, buffers, attrs["WEIGHTS_0"].asInt(-1));
                const auto idxR   = makeAccessor(root, buffers, pr["indices"].asInt(-1));

                std::vector<Vertex> verts(posR.count);
                for (usize v = 0; v < posR.count; ++v)
                {
                    verts[v].position = { posR.readFloat(v, 0), posR.readFloat(v, 1), -posR.readFloat(v, 2) };
                    if (normR.valid() && v < normR.count)
                        verts[v].normal = Vec3{ normR.readFloat(v, 0), normR.readFloat(v, 1), -normR.readFloat(v, 2) }.normalized();
                    if (uvR.valid() && v < uvR.count)
                        verts[v].texCoord = { uvR.readFloat(v, 0), uvR.readFloat(v, 1) };
                    if (colR.valid() && v < colR.count)
                        verts[v].color = { colR.readFloat(v, 0), colR.readFloat(v, 1), colR.readFloat(v, 2),
                                           colR.numComps >= 4 ? colR.readFloat(v, 3) : 1.0f };
                    if (jntR.valid() && wgtR.valid() && v < jntR.count && v < wgtR.count)
                    {
                        anySkinned = true;
                        for (u32 k = 0; k < 4; ++k) verts[v].boneIndices[k] = jntR.readUint(v, k);
                        const f32 w0 = wgtR.readFloat(v, 0), w1 = wgtR.readFloat(v, 1);
                        const f32 w2 = wgtR.readFloat(v, 2), w3 = wgtR.readFloat(v, 3);
                        const f32 sum = w0 + w1 + w2 + w3;
                        verts[v].boneWeights = (sum > 1e-5f) ? Vec4{ w0 / sum, w1 / sum, w2 / sum, w3 / sum } : Vec4{ 1, 0, 0, 0 };
                    }
                }

                std::vector<u32> indices;
                if (idxR.valid())
                {
                    indices.resize(idxR.count);
                    for (usize k = 0; k < idxR.count; ++k) indices[k] = idxR.readUint(k);
                }
                else
                {
                    indices.resize(verts.size());
                    for (usize k = 0; k < verts.size(); ++k) indices[k] = static_cast<u32>(k);
                }

                Mesh tmpPrim(mName + "_P" + std::to_string(pi));
                tmpPrim.setGeometry(std::move(verts), std::move(indices));
                if (!normR.valid()) tmpPrim.calculateNormals();
                tmpPrim.calculateTangents();

                const i32 matIdx = pr["material"].asInt(-1);
                MaterialHandle matH = assets.findMaterial("BrushedSteel");
                std::string matName = "BrushedSteel";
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

                // Acheron 9.0: Import glTF Morph Targets (Facial & Mesh Blendshapes!)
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
                        const auto mpR = makeAccessor(root, buffers, jTargets[ti]["POSITION"].asInt(-1));
                        const auto mnR = makeAccessor(root, buffers, jTargets[ti]["NORMAL"].asInt(-1));
                        for (usize v = 0; v < posR.count; ++v)
                        {
                            if (mpR.valid() && v < mpR.count)
                                mt.positionDeltas[vOff + v] = { mpR.readFloat(v, 0), mpR.readFloat(v, 1), -mpR.readFloat(v, 2) };
                            if (mnR.valid() && v < mnR.count)
                                mt.normalDeltas[vOff + v] = { mnR.readFloat(v, 0), mnR.readFloat(v, 1), -mnR.readFloat(v, 2) };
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

            auto mesh = std::make_unique<Mesh>(mName);
            mesh->setGeometry(std::move(mergedVerts), std::move(mergedIndices));
            mesh->clearSubMeshes();
            for (auto& sm : subMeshes) mesh->addSubMesh(std::move(sm));
            for (auto& mt : mergedMorphs) mesh->addMorphTarget(std::move(mt));
            mesh->calculateBounds();

            const MeshHandle mh = assets.registerMesh(std::move(mesh));

            result.meshes.push_back(GltfImportedMesh{
                .name         = mName,
                .mesh         = mh,
                .material     = primaryMat,
                .meshName     = mName,
                .materialName = primaryMatName,
                .skeleton     = (anySkinned ? result.skeleton : SkeletonHandle{}),
                .skeletonName = (anySkinned ? result.skeletonName : "")
            });
        }

        if (result.meshes.empty())
            return std::unexpected("glTF file contained no renderable mesh primitives: " + filePath);

        ACH_LOG_INFO("Assets", "Imported glTF/GLB '{}' ({} meshes, {} materials, {} anim clips).",
            stem, result.meshes.size(), matHandles.size(), result.animationClipNames.size());
        return result;
    }
}
