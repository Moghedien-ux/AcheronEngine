// T23.2: Clothing tool — recipe asset, selection, seamless mesh splitting, bone-weight initial paint,
// WeightSurface/brushWeights reuse, and entity application. See Garment.h and Docs/Gameplay/Phase23.md.
#include <Acheron/Content/Garment.h>
#include <Acheron/Anim/DynamicBones.h>
#include <Acheron/Anim/Retarget.h>
#include <Acheron/Core/JsonWriter.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/World/Scene.h>
#include <algorithm>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <queue>
#include <unordered_map>
#include <unordered_set>

namespace acheron::content
{
    namespace
    {
        constexpr usize kMaxGarmentPoints = 2'000'000;
        constexpr char kBase64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

        std::string lower(std::string_view s)
        {
            std::string out(s);
            for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return out;
        }

        std::string toBase64(const u8* d, usize n)
        {
            std::string s;
            s.reserve((n + 2) / 3 * 4);
            for (usize i = 0; i < n; i += 3)
            {
                const u32 v = (u32{ d[i] } << 16) | (i + 1 < n ? (u32{ d[i + 1] } << 8) : 0u) | (i + 2 < n ? u32{ d[i + 2] } : 0u);
                s += kBase64[(v >> 18) & 63];
                s += kBase64[(v >> 12) & 63];
                s += i + 1 < n ? kBase64[(v >> 6) & 63] : '=';
                s += i + 2 < n ? kBase64[v & 63] : '=';
            }
            return s;
        }

        std::optional<std::vector<u8>> fromBase64(std::string_view s)
        {
            std::vector<u8> out;
            out.reserve((s.size() / 4) * 3);
            u32 v = 0, bits = 0;
            for (const char c : s)
            {
                if (c == '=') break;
                const char* at = std::char_traits<char>::find(kBase64, 64, c);
                if (!at) return std::nullopt;
                v = (v << 6) | static_cast<u32>(at - kBase64);
                if ((bits += 6) >= 8) { bits -= 8; out.push_back(static_cast<u8>(v >> bits)); }
            }
            return out;
        }

        struct PlaceCell { i32 x, y, z; bool operator==(const PlaceCell&) const = default; };
        struct PlaceCellHash
        {
            usize operator()(const PlaceCell& c) const noexcept
            {
                return static_cast<usize>((static_cast<u64>(static_cast<u32>(c.x)) * 73856093ull) ^
                                          (static_cast<u64>(static_cast<u32>(c.y)) * 19349663ull) ^
                                          (static_cast<u64>(static_cast<u32>(c.z)) * 83492791ull));
            }
        };
        PlaceCell pCell(const Vec3& p, f32 sz)
        {
            return { static_cast<i32>(std::floor(p.x / sz)), static_cast<i32>(std::floor(p.y / sz)), static_cast<i32>(std::floor(p.z / sz)) };
        }

        // Spatial lookup by 3D position so recipes survive vertex-order changes on re-import (matching Rig.cpp).
        class PositionIndex
        {
        public:
            static constexpr f32 kTol  = 1e-4f;   // 0.1 mm matching tolerance
            static constexpr f32 kCell = 2e-3f;

            void reserve(usize n) { m_cells.reserve(n); }
            u32 add(const Vec3& p)
            {
                if (const u32 f = find(p, 1e-5f); f != ~0u) return f;
                const u32 id = static_cast<u32>(m_pos.size());
                m_pos.push_back(p);
                m_next.push_back(~0u);
                const auto [it, fresh] = m_cells.try_emplace(pCell(p, kCell), id);
                if (!fresh) { m_next[id] = it->second; it->second = id; }
                return id;
            }
            u32 find(const Vec3& p, f32 within = kTol) const
            {
                const PlaceCell lo = pCell(p - Vec3{ within, within, within }, kCell);
                const PlaceCell hi = pCell(p + Vec3{ within, within, within }, kCell);
                u32 best = ~0u;
                f32 bestD2 = within * within;
                for (i32 x = lo.x; x <= hi.x; ++x)
                    for (i32 y = lo.y; y <= hi.y; ++y)
                        for (i32 z = lo.z; z <= hi.z; ++z)
                            if (const auto it = m_cells.find({ x, y, z }); it != m_cells.end())
                                for (u32 k = it->second; k != ~0u; k = m_next[k])
                                    if (const f32 d2 = (m_pos[k] - p).lengthSq(); d2 <= bestD2) { bestD2 = d2; best = k; }
                return best;
            }
            const std::vector<Vec3>& positions() const { return m_pos; }

        private:
            std::unordered_map<PlaceCell, u32, PlaceCellHash> m_cells;
            std::vector<Vec3> m_pos;
            std::vector<u32> m_next;
        };

        void mixHash(u64& h, u64 v) { h = (h ^ v) * 1099511628211ull; h ^= h >> 29; }
        void mixStr(u64& h, std::string_view s) { for (const char c : s) mixHash(h, static_cast<u8>(c)); }

        bool isGarmentBoneName(std::string_view name)
        {
            const std::string l = lower(name);
            for (const char* kw : { "coat", "skirt", "cape", "cloak", "cloth", "robe", "flap", "hem", "dress", "sash", "scarf", "tunic", "drape", "apron", "tabard", "mantle", "sleeve" })
                if (l.find(kw) != std::string::npos) return true;
            return false;
        }

        // Gather bone indices for `names`, optionally adding all descendants in `skeleton`.
        std::vector<bool> gatherBoneMask(const SkeletonAsset& skeleton, std::span<const std::string> names, bool descendants)
        {
            const usize n = skeleton.bones.size();
            std::vector<bool> mask(n, false);
            for (const std::string& name : names)
                if (const i32 b = skeleton.findBone(name); b >= 0) mask[static_cast<usize>(b)] = true;
            if (descendants)
            {
                bool added = true;
                while (added)
                {
                    added = false;
                    for (usize i = 0; i < n; ++i)
                    {
                        if (mask[i]) continue;
                        const i32 p = skeleton.bones[i].parentIndex;
                        if (p >= 0 && static_cast<usize>(p) < n && mask[static_cast<usize>(p)]) { mask[i] = true; added = true; }
                    }
                }
            }
            return mask;
        }

        f32 smoothstep(f32 a, f32 b, f32 x)
        {
            const f32 t = std::clamp((x - a) / (std::max)(b - a, 1e-6f), 0.0f, 1.0f);
            return t * t * (3.0f - 2.0f * t);
        }

        const char* selectionModeName(GarmentSelectionMode m)
        {
            switch (m)
            {
                case GarmentSelectionMode::WholeMesh: return "WholeMesh";
                case GarmentSelectionMode::Material:  return "Material";
                case GarmentSelectionMode::Bones:     return "Bones";
                case GarmentSelectionMode::BoneGroup: return "BoneGroup";
                case GarmentSelectionMode::Brush:     return "Brush";
            }
            return "WholeMesh";
        }

        std::optional<GarmentSelectionMode> parseSelectionMode(std::string_view s)
        {
            if (s == "WholeMesh") return GarmentSelectionMode::WholeMesh;
            if (s == "Material")  return GarmentSelectionMode::Material;
            if (s == "Bones")     return GarmentSelectionMode::Bones;
            if (s == "BoneGroup") return GarmentSelectionMode::BoneGroup;
            if (s == "Brush")     return GarmentSelectionMode::Brush;
            return std::nullopt;
        }

        // Static 2-bone dummy skeleton used to delegate garment scalar channel painting to content::brushWeights!
        const SkeletonAsset& scalarBrushSkeleton()
        {
            static const SkeletonAsset s = [] {
                SkeletonAsset sk{};
                sk.name = "GarmentBrush";
                BoneInfo a{}, b{};
                a.name = "Value"; a.parentIndex = -1;
                b.name = "Rest";  b.parentIndex = 0;
                sk.bones = { a, b };
                return sk;
            }();
            return s;
        }
        const std::vector<i32>& scalarBrushMirror()
        {
            static const std::vector<i32> m{ 0, 1 };
            return m;
        }
    }

    // ---- Serialization ------------------------------------------------------------------------------------------
    JsonValue writeGarment(const GarmentRecipe& r)
    {
        JsonValue::Object o;
        o["format"]              = "AcheronGarment";
        o["version"]             = 1;
        o["name"]                = r.name;
        o["sourceMesh"]          = r.sourceMesh;
        o["skeleton"]            = r.skeleton;
        o["selectionMode"]       = selectionModeName(r.selectionMode);
        o["includeDescendants"]  = r.includeDescendants;
        o["boneGroup"]           = r.boneGroup;
        o["boneWeightThreshold"] = r.boneWeightThreshold;

        JsonValue::Array mats, bones;
        for (const std::string& m : r.materials) mats.emplace_back(m);
        for (const std::string& b : r.bones)     bones.emplace_back(b);
        o["materials"] = JsonValue(std::move(mats));
        o["bones"]     = JsonValue(std::move(bones));

        if (!r.brushPlaces.empty())
        {
            std::vector<u8> bytes(r.brushPlaces.size() * 12);
            std::memcpy(bytes.data(), r.brushPlaces.data(), bytes.size());
            o["brushPlaces"] = toBase64(bytes.data(), bytes.size());
        }
        if (!r.paint.empty())
        {
            // 24 bytes per painted place: Vec3 position (12) + f32 freedom (4) + f32 stiffness (4) + f32 bodyDistance (4)
            std::vector<u8> bytes(r.paint.size() * 24);
            for (usize i = 0; i < r.paint.size(); ++i)
            {
                const GarmentPaintPoint& p = r.paint[i];
                std::memcpy(&bytes[i * 24 + 0],  &p.position, 12);
                std::memcpy(&bytes[i * 24 + 12], &p.freedom, 4);
                std::memcpy(&bytes[i * 24 + 16], &p.stiffness, 4);
                std::memcpy(&bytes[i * 24 + 20], &p.bodyDistance, 4);
            }
            o["paint"] = toBase64(bytes.data(), bytes.size());
        }

        o["layer"]             = r.layer;
        o["layerGap"]          = r.layerGap;
        o["lodDistance"]       = r.lodDistance;
        o["lodTransition"]     = r.lodTransition;
        o["fallback"]          = r.fallback == GarmentFallbackMode::DynamicBones ? "DynamicBones" : "PlainAnimation";
        o["useProxy"]          = r.useProxy;
        o["proxyMaxParticles"] = static_cast<f64>(r.proxyMaxParticles);
        o["maxDistance"]       = r.maxDistance;
        o["stretchStiffness"]  = r.stretchStiffness;
        o["bendStiffness"]     = r.bendStiffness;
        o["damping"]           = r.damping;
        o["airDrag"]           = r.airDrag;
        o["windStrength"]      = r.windStrength;
        o["gravity"]           = r.gravity;
        o["thickness"]         = r.thickness;
        o["margin"]            = r.margin;
        o["friction"]          = r.friction;
        o["backstop"]          = r.backstop;
        o["steps"]             = r.steps;
        return JsonValue(std::move(o));
    }

    std::optional<GarmentRecipe> readGarment(const JsonValue& j, std::string* error)
    {
        const auto fail = [&](std::string why) -> std::optional<GarmentRecipe> {
            if (error) *error = std::move(why);
            return std::nullopt;
        };
        if (!j.isObject()) return fail("garment file is not a JSON object");
        if (j["format"].asString() != "AcheronGarment") return fail("not an AcheronGarment file");
        if (j["version"].asInt() != 1) return fail(std::format("unsupported garment version {}", j["version"].asInt()));

        GarmentRecipe r{};
        r.name       = j["name"].asString();
        r.sourceMesh = j["sourceMesh"].asString();
        r.skeleton   = j["skeleton"].asString();
        if (r.sourceMesh.empty()) return fail("garment names no sourceMesh");

        const std::string modeStr = j.contains("selectionMode") ? j["selectionMode"].asString() : std::string("WholeMesh");
        const auto mode = parseSelectionMode(modeStr);
        if (!mode) return fail(std::format("unknown selectionMode '{}'", modeStr));
        r.selectionMode       = *mode;
        r.includeDescendants  = j["includeDescendants"].asBool(true);
        r.boneGroup           = j["boneGroup"].asString();
        r.boneWeightThreshold = j["boneWeightThreshold"].asFloat(0.35f);
        if (!std::isfinite(r.boneWeightThreshold) || r.boneWeightThreshold < 0.0f || r.boneWeightThreshold > 1.0f)
            return fail("invalid boneWeightThreshold");

        for (const JsonValue& x : j["materials"].asArray()) if (!x.asString().empty()) r.materials.push_back(x.asString());
        for (const JsonValue& x : j["bones"].asArray())     if (!x.asString().empty()) r.bones.push_back(x.asString());

        if (j.contains("brushPlaces"))
        {
            const auto bytes = fromBase64(j["brushPlaces"].asString());
            if (!bytes || bytes->size() % 12 != 0 || bytes->size() / 12 > kMaxGarmentPoints)
                return fail("damaged brushPlaces data");
            r.brushPlaces.resize(bytes->size() / 12);
            std::memcpy(r.brushPlaces.data(), bytes->data(), bytes->size());
            for (const Vec3& p : r.brushPlaces)
                if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z) || p.length() > 1e5f)
                    return fail("corrupt brushPlaces coordinate");
        }
        if (j.contains("paint"))
        {
            const auto bytes = fromBase64(j["paint"].asString());
            if (!bytes || bytes->size() % 24 != 0 || bytes->size() / 24 > kMaxGarmentPoints)
                return fail("damaged paint data");
            r.paint.resize(bytes->size() / 24);
            for (usize i = 0; i < r.paint.size(); ++i)
            {
                GarmentPaintPoint& p = r.paint[i];
                std::memcpy(&p.position,     &(*bytes)[i * 24 + 0], 12);
                std::memcpy(&p.freedom,      &(*bytes)[i * 24 + 12], 4);
                std::memcpy(&p.stiffness,    &(*bytes)[i * 24 + 16], 4);
                std::memcpy(&p.bodyDistance, &(*bytes)[i * 24 + 20], 4);
                if (!std::isfinite(p.position.x) || !std::isfinite(p.position.y) || !std::isfinite(p.position.z) ||
                    p.position.length() > 1e5f || !std::isfinite(p.freedom) || !std::isfinite(p.stiffness) || !std::isfinite(p.bodyDistance))
                    return fail("corrupt paint sample");
                p.freedom      = std::clamp(p.freedom, 0.0f, 1.0f);
                p.stiffness    = std::clamp(p.stiffness, 0.0f, 1.0f);
                p.bodyDistance = std::clamp(p.bodyDistance, 0.0f, 0.5f);
            }
        }

        const auto finiteOrFail = [&](const char* key, f32 def, f32 lo, f32 hi, f32& out) -> bool {
            const f32 v = j[key].asFloat(def);
            if (!std::isfinite(v)) return false;
            out = std::clamp(v, lo, hi);
            return true;
        };
        const GarmentRecipe def{};
        r.layer = std::clamp(j["layer"].asInt(def.layer), 0, 8);
        const std::string fb = j.contains("fallback") ? j["fallback"].asString() : std::string("DynamicBones");
        if (fb != "DynamicBones" && fb != "PlainAnimation") return fail(std::format("unknown fallback '{}'", fb));
        r.fallback = fb == "PlainAnimation" ? GarmentFallbackMode::PlainAnimation : GarmentFallbackMode::DynamicBones;
        r.useProxy = j["useProxy"].asBool(def.useProxy);
        r.proxyMaxParticles = static_cast<u32>(std::clamp(j["proxyMaxParticles"].asInt(static_cast<i32>(def.proxyMaxParticles)), 128, static_cast<i32>(world::kClothMaxParticles)));
        r.steps = std::clamp(j["steps"].asInt(def.steps), 2, 32);

        if (!finiteOrFail("layerGap", def.layerGap, 0.001f, 0.1f, r.layerGap) ||
            !finiteOrFail("lodDistance", def.lodDistance, 0.0f, 500.0f, r.lodDistance) ||
            !finiteOrFail("lodTransition", def.lodTransition, 0.05f, 3.0f, r.lodTransition) ||
            !finiteOrFail("maxDistance", def.maxDistance, 0.0f, 5.0f, r.maxDistance) ||
            !finiteOrFail("stretchStiffness", def.stretchStiffness, 0.0f, 1.0f, r.stretchStiffness) ||
            !finiteOrFail("bendStiffness", def.bendStiffness, 0.0f, 1.0f, r.bendStiffness) ||
            !finiteOrFail("damping", def.damping, 0.0f, 20.0f, r.damping) ||
            !finiteOrFail("airDrag", def.airDrag, 0.0f, 20.0f, r.airDrag) ||
            !finiteOrFail("windStrength", def.windStrength, 0.0f, 4.0f, r.windStrength) ||
            !finiteOrFail("gravity", def.gravity, -1.0f, 4.0f, r.gravity) ||
            !finiteOrFail("thickness", def.thickness, 0.0f, 50.0f, r.thickness) ||
            !finiteOrFail("margin", def.margin, 0.0f, 0.5f, r.margin) ||
            !finiteOrFail("friction", def.friction, 0.0f, 1.0f, r.friction) ||
            !finiteOrFail("backstop", def.backstop, -1.0f, 1.0f, r.backstop))
            return fail("non-finite simulation parameter");

        return r;
    }

    u64 loadGarmentFile(AssetDatabase& assets, const std::string& path)
    {
        std::ifstream f(assets.contentRoot() + path, std::ios::binary);
        if (!f) { ACH_LOG_WARN("Garment", "Cannot open {}", path); return 0; }
        const std::string text{ std::istreambuf_iterator<char>(f), {} };
        const auto json = JsonValue::parse(text);
        std::string why = "not valid JSON";
        auto recipe = json ? readGarment(*json, &why) : std::nullopt;
        if (!recipe) { ACH_LOG_WARN("Garment", "{} skipped: {}", path, why); return 0; }
        recipe->path = path;
        return assets.setGarment(std::move(*recipe));
    }

    bool saveGarmentFile(AssetDatabase& assets, const std::string& path)
    {
        const GarmentRecipe* r = assets.garment(AssetDatabase::idFromPath(path));
        if (!r) return false;
        const std::filesystem::path file = assets.contentRoot() + path;
        std::error_code ec;
        std::filesystem::create_directories(file.parent_path(), ec);
        std::filesystem::path fresh = file;
        fresh += ".new";
        {
            std::ofstream f(fresh, std::ios::binary | std::ios::trunc);
            f << json::write(writeGarment(*r), true);
            if (!f.good()) return false;
        }
        std::filesystem::rename(fresh, file, ec);
        return !ec;
    }

    // ---- Selection & Seamless Mesh Split ------------------------------------------------------------------------
    void selectGarmentTriangles(const MeshAsset& mesh, const SkeletonAsset* skeleton, const RigAsset* rig,
                                const GarmentRecipe& recipe, std::string_view entityMaterialName,
                                std::vector<u8>& outVertSelected, std::vector<u8>& outTriSelected)
    {
        const usize vCount = mesh.cpuVertices.size();
        const usize usedIdx = mesh.lods.empty() ? mesh.cpuIndices.size() : (std::min)(mesh.cpuIndices.size(), static_cast<usize>(mesh.lods[0].indexCount));
        const usize tCount = usedIdx / 3;
        outVertSelected.assign(vCount, 0u);
        outTriSelected.assign(tCount, 0u);
        if (vCount == 0 || tCount == 0) return;

        if (recipe.selectionMode == GarmentSelectionMode::WholeMesh)
        {
            std::fill(outVertSelected.begin(), outVertSelected.end(), u8{ 1 });
            std::fill(outTriSelected.begin(), outTriSelected.end(), u8{ 1 });
            return;
        }

        if (recipe.selectionMode == GarmentSelectionMode::Material)
        {
            const std::string matLow = lower(entityMaterialName);
            bool matched = recipe.materials.empty();
            for (const std::string& want : recipe.materials)
                if (lower(want) == matLow) { matched = true; break; }
            if (matched)
            {
                std::fill(outVertSelected.begin(), outVertSelected.end(), u8{ 1 });
                std::fill(outTriSelected.begin(), outTriSelected.end(), u8{ 1 });
            }
            return;
        }

        if ((recipe.selectionMode == GarmentSelectionMode::Bones || recipe.selectionMode == GarmentSelectionMode::BoneGroup) &&
            skeleton && mesh.cpuSkinWeights.size() == vCount)
        {
            std::vector<std::string> boneList;
            bool desc = recipe.includeDescendants;
            if (recipe.selectionMode == GarmentSelectionMode::BoneGroup)
            {
                if (const RigGroup* g = rig ? rig->group(recipe.boneGroup) : nullptr) boneList = g->bones;
                desc = false;
            }
            else
            {
                boneList = recipe.bones;
            }
            const std::vector<bool> mask = gatherBoneMask(*skeleton, boneList, desc);
            const f32 thresh = std::clamp(recipe.boneWeightThreshold, 0.01f, 0.99f);
            for (usize i = 0; i < vCount; ++i)
            {
                f32 w = 0.0f;
                for (u32 k = 0; k < 4; ++k)
                    if (mesh.cpuSkinWeights[i].joints[k] < mask.size() && mask[mesh.cpuSkinWeights[i].joints[k]])
                        w += mesh.cpuSkinWeights[i].weights[k];
                if (w >= thresh) outVertSelected[i] = 1u;
            }
        }
        else if (recipe.selectionMode == GarmentSelectionMode::Brush && !recipe.brushPlaces.empty())
        {
            PositionIndex idx;
            idx.reserve(recipe.brushPlaces.size());
            for (const Vec3& p : recipe.brushPlaces) (void)idx.add(p);
            for (usize i = 0; i < vCount; ++i)
                if (idx.find(mesh.cpuVertices[i].position, PositionIndex::kTol) != ~0u)
                    outVertSelected[i] = 1u;
        }

        // Propagate vertex selection to welded places so UV seams never split inconsistently.
        const WeightSurface surf = weightSurface(mesh.cpuVertices, std::span(mesh.cpuIndices).first(usedIdx));
        std::vector<u8> placeSel(surf.place.size(), 0u);
        for (usize i = 0; i < vCount; ++i) if (outVertSelected[i]) placeSel[surf.placeOf[i]] = 1u;
        for (usize i = 0; i < vCount; ++i) outVertSelected[i] = placeSel[surf.placeOf[i]];

        // Select triangles where at least 2 corners (majority) are selected; this yields a clean cut contour.
        for (usize t = 0; t < tCount; ++t)
        {
            const u32 c = outVertSelected[mesh.cpuIndices[t * 3 + 0]] +
                          outVertSelected[mesh.cpuIndices[t * 3 + 1]] +
                          outVertSelected[mesh.cpuIndices[t * 3 + 2]];
            if (c >= 2) outTriSelected[t] = 1u;
        }
    }

    SplitGarmentResult splitGarmentMesh(const MeshAsset& mesh, std::span<const u8> triSelected)
    {
        SplitGarmentResult res{};
        const usize vCount = mesh.cpuVertices.size();
        const usize usedIdx = mesh.lods.empty() ? mesh.cpuIndices.size() : (std::min)(mesh.cpuIndices.size(), static_cast<usize>(mesh.lods[0].indexCount));
        const usize tCount = usedIdx / 3;
        if (vCount == 0 || tCount == 0 || triSelected.size() != tCount) return res;

        u32 selTris = 0;
        for (const u8 s : triSelected) selTris += s != 0u ? 1u : 0u;
        if (selTris == 0) return res;

        const bool hasWeights = mesh.cpuSkinWeights.size() == vCount;
        const std::span<const u32> indices = std::span(mesh.cpuIndices).first(usedIdx);
        const WeightSurface surf = weightSurface(mesh.cpuVertices, indices);

        // Identify which welded places touch selected vs unselected triangles -> cut boundary places!
        std::vector<u8> placeInCloth(surf.place.size(), 0u), placeInBody(surf.place.size(), 0u);
        for (usize t = 0; t < tCount; ++t)
        {
            auto& dst = triSelected[t] ? placeInCloth : placeInBody;
            for (u32 k = 0; k < 3; ++k) dst[surf.placeOf[indices[t * 3 + k]]] = 1u;
        }

        res.split = (selTris < tCount);

        auto buildPart = [&](bool wantSelected, MeshData& out, std::vector<u8>* outCut, std::vector<u32>* outSrc) {
            std::vector<u32> remap(vCount, ~0u);
            for (usize t = 0; t < tCount; ++t)
            {
                if ((triSelected[t] != 0u) != wantSelected) continue;
                for (u32 k = 0; k < 3; ++k)
                {
                    const u32 sv = indices[t * 3 + k];
                    u32& dv = remap[sv];
                    if (dv == ~0u)
                    {
                        dv = static_cast<u32>(out.vertices.size());
                        // Exact vertex copy (position, normal, tangent, uv) and exact SkinWeight -> 0.000 mm seam!
                        out.vertices.push_back(mesh.cpuVertices[sv]);
                        if (hasWeights) out.skinWeights.push_back(mesh.cpuSkinWeights[sv]);
                        if (outSrc) outSrc->push_back(sv);
                        if (outCut)
                        {
                            const u32 pl = surf.placeOf[sv];
                            outCut->push_back((placeInCloth[pl] && placeInBody[pl]) ? u8{ 1 } : u8{ 0 });
                        }
                    }
                    out.indices.push_back(dv);
                }
            }
            for (const MorphTarget& m : mesh.morphs)
            {
                MorphTarget& nm = out.morphs.emplace_back(m);
                nm.deltas.clear();
                for (MorphTarget::Delta d : m.deltas)
                    if (d.vertex < remap.size() && remap[d.vertex] != ~0u) { d.vertex = remap[d.vertex]; nm.deltas.push_back(d); }
            }
        };

        buildPart(true, res.clothMesh, &res.cutBoundary, &res.sourceVertexOf);
        if (res.split)
        {
            buildPart(false, res.remainderMesh, nullptr, nullptr);
            if (mesh.lods.size() > 1 && hasWeights && !res.remainderMesh.indices.empty()) makeSkinnedLods(res.remainderMesh);
        }
        return res;
    }

    // ---- Initial Paint from Bone Weights + Position-Keyed Recipe Paint ------------------------------------------
    std::vector<std::string> detectGarmentBones(const SkeletonAsset& skeleton, const MeshAsset& mesh)
    {
        const usize n = skeleton.bones.size();
        if (n == 0) return {};

        std::vector<bool> used(n, false);
        for (const auto& [j, b] : mesh.jointBounds) if (j < n) used[j] = true;
        if (mesh.jointBounds.empty())
            for (const SkinWeight& sw : mesh.cpuSkinWeights)
                for (u32 k = 0; k < 4; ++k) if (sw.weights[k] > 0.1f && sw.joints[k] < n) used[sw.joints[k]] = true;

        std::vector<bool> subtreeUsed = used;
        std::vector<bool> hasChild(n, false);
        for (usize i = 0; i < n; ++i)
        {
            const i32 p = skeleton.bones[i].parentIndex;
            if (p >= 0 && static_cast<usize>(p) < n) hasChild[static_cast<usize>(p)] = true;
        }
        bool changed = true;
        while (changed)
        {
            changed = false;
            for (usize i = 0; i < n; ++i)
            {
                if (!subtreeUsed[i]) continue;
                const i32 p = skeleton.bones[i].parentIndex;
                if (p >= 0 && static_cast<usize>(p) < n && !subtreeUsed[static_cast<usize>(p)])
                {
                    subtreeUsed[static_cast<usize>(p)] = true;
                    changed = true;
                }
            }
        }

        // Language-agnostic detection via T22.5 humanoid retargeting roles (works on unnamed "b01".."b95" skeletons).
        // Names are only used as a secondary hint (or fallback for non-humanoid skeletons).
        const anim::BoneMap map = anim::suggestBoneMap(skeleton);
        if (map.mappedCount() >= 6)
        {
            std::vector<bool> isHumanoid(n, false);
            for (const anim::BoneMapEntry& e : map.entries)
            {
                if (e.boneIndex < 0 || static_cast<usize>(e.boneIndex) >= n) continue;
                for (i32 cur = e.boneIndex, guard = 0; cur >= 0 && static_cast<usize>(cur) < n && guard++ < 256;
                     cur = skeleton.bones[static_cast<usize>(cur)].parentIndex)
                {
                    isHumanoid[static_cast<usize>(cur)] = true;
                }
            }
            auto markDescendants = [&](i32 root, std::vector<bool>& out) {
                if (root < 0 || static_cast<usize>(root) >= n) return;
                bool more = true;
                while (more)
                {
                    more = false;
                    for (usize i = 0; i < n; ++i)
                    {
                        if (out[i]) continue;
                        const i32 p = skeleton.bones[i].parentIndex;
                        if (p == root || (p >= 0 && static_cast<usize>(p) < n && out[static_cast<usize>(p)]))
                        {
                            out[i] = true;
                            more = true;
                        }
                    }
                }
            };
            std::vector<bool> underExtremity(n, false), underHead(n, false);
            for (anim::HumanoidBone hb : { anim::HumanoidBone::LeftHand, anim::HumanoidBone::RightHand,
                                           anim::HumanoidBone::LeftFoot, anim::HumanoidBone::RightFoot,
                                           anim::HumanoidBone::LeftToe,  anim::HumanoidBone::RightToe })
                markDescendants(map.boneIndex(hb), underExtremity);
            markDescendants(map.boneIndex(anim::HumanoidBone::Head), underHead);

            std::vector<bool> cand(n, false);
            for (usize i = 0; i < n; ++i)
            {
                if (isHumanoid[i] || underExtremity[i] || !subtreeUsed[i]) continue;
                if (underHead[i] && !hasChild[i] && !isGarmentBoneName(skeleton.bones[i].name)) continue;
                cand[i] = true;
            }
            std::vector<std::string> roots;
            for (usize i = 0; i < n; ++i)
            {
                if (!cand[i]) continue;
                const i32 p = skeleton.bones[i].parentIndex;
                if (p < 0 || static_cast<usize>(p) >= n) continue;
                if (cand[static_cast<usize>(p)]) continue;
                bool hangsOnBody = false;
                for (i32 cur = p, guard = 0; cur >= 0 && static_cast<usize>(cur) < n && guard++ < 256;
                     cur = skeleton.bones[static_cast<usize>(cur)].parentIndex)
                {
                    if (isHumanoid[static_cast<usize>(cur)]) { hangsOnBody = true; break; }
                }
                if (hangsOnBody) roots.push_back(skeleton.bones[i].name);
            }
            if (!roots.empty()) return roots;
        }

        // Fallback hint by name for non-humanoid rigs or meshes where all garment bones fell outside humanoid detection.
        std::vector<bool> isGarment(n, false);
        for (usize i = 0; i < n; ++i)
            if (subtreeUsed[i] && isGarmentBoneName(skeleton.bones[i].name)) isGarment[i] = true;

        std::vector<std::string> roots;
        for (usize i = 0; i < n; ++i)
        {
            if (!isGarment[i]) continue;
            const i32 p = skeleton.bones[i].parentIndex;
            if (p < 0 || !isGarment[static_cast<usize>(p)]) roots.push_back(skeleton.bones[i].name);
        }
        return roots;
    }

    void computeGarmentPaint(const MeshData& clothMesh, const SkeletonAsset* skeleton, const RigAsset* rig,
                             const GarmentRecipe& recipe, std::span<const u8> cutBoundary,
                             std::vector<f32>& outFreedom, std::vector<f32>& outStiffness, std::vector<f32>& outBodyDistance)
    {
        const usize vCount = clothMesh.vertices.size();
        outFreedom.assign(vCount, 1.0f);
        outStiffness.assign(vCount, 1.0f);
        outBodyDistance.assign(vCount, std::clamp(recipe.margin, 0.0f, 0.5f));
        if (vCount == 0) return;

        // Determine garment bone mask (explicit recipe bones -> rig group -> auto-detected garment chains)
        std::vector<bool> garmentMask;
        bool hasGarmentBones = false;
        if (skeleton && !skeleton->bones.empty() && clothMesh.skinWeights.size() == vCount)
        {
            std::vector<std::string> boneNames = recipe.bones;
            bool desc = recipe.includeDescendants;
            if (boneNames.empty() && recipe.selectionMode == GarmentSelectionMode::BoneGroup && rig)
            {
                if (const RigGroup* g = rig->group(recipe.boneGroup)) { boneNames = g->bones; desc = false; }
            }
            if (boneNames.empty())
            {
                MeshAsset tmp{};
                tmp.cpuSkinWeights = clothMesh.skinWeights;
                boneNames = detectGarmentBones(*skeleton, tmp);
                desc = true;
            }
            if (!boneNames.empty())
            {
                garmentMask = gatherBoneMask(*skeleton, boneNames, desc);
                hasGarmentBones = std::any_of(garmentMask.begin(), garmentMask.end(), [](bool b) { return b; });
            }
        }

        // Compute mesh height bounds for fallback / vertical ramp
        f32 minY = 1e9f, maxY = -1e9f;
        for (const Vertex& v : clothMesh.vertices) { minY = (std::min)(minY, v.position.y); maxY = (std::max)(maxY, v.position.y); }
        const f32 spanY = (std::max)(maxY - minY, 1e-4f);

        // Build welded surface for geodesic distance from pinned/cut places
        const WeightSurface surf = weightSurface(clothMesh.vertices, clothMesh.indices);
        const usize pCount = surf.place.size();
        std::vector<bool> pinnedPlace(pCount, false);
        std::vector<f32> garmentW(vCount, 0.0f);

        u32 pinnedCount = 0;
        for (usize i = 0; i < vCount; ++i)
        {
            const bool onCut = i < cutBoundary.size() && cutBoundary[i] != 0u;
            if (onCut) { pinnedPlace[surf.placeOf[i]] = true; ++pinnedCount; }
            if (hasGarmentBones)
            {
                f32 gw = 0.0f;
                for (u32 k = 0; k < 4; ++k)
                    if (clothMesh.skinWeights[i].joints[k] < garmentMask.size() && garmentMask[clothMesh.skinWeights[i].joints[k]])
                        gw += clothMesh.skinWeights[i].weights[k];
                garmentW[i] = std::clamp(gw, 0.0f, 1.0f);
                // Vertices strongly bound to trunk/body bones (>= 85% trunk weight) hold on (freedom = 0);
                // hip-crease blend rows stay free with smooth freedom ramp so lifted thighs never fight a pinned rim.
                if (gw <= 0.15f) { pinnedPlace[surf.placeOf[i]] = true; ++pinnedCount; }
            }
        }

        // If no cut seam and no trunk-bound vertices pinned anything, pin the upper 4% of height (like T13.5 default).
        if (pinnedCount == 0)
        {
            const f32 topEdge = maxY - spanY * 0.04f;
            for (usize i = 0; i < vCount; ++i)
                if (clothMesh.vertices[i].position.y >= topEdge) { pinnedPlace[surf.placeOf[i]] = true; ++pinnedCount; }
        }

        // Geodesic distance from pinned/cut places over the cloth surface -> smooth freedom ramp!
        std::vector<f32> dist(pCount, 1e9f);
        using Node = std::pair<f32, u32>;
        std::priority_queue<Node, std::vector<Node>, std::greater<>> pq;
        for (u32 p = 0; p < pCount; ++p)
            if (pinnedPlace[p]) { dist[p] = 0.0f; pq.push({ 0.0f, p }); }
        while (!pq.empty())
        {
            const auto [d, p] = pq.top();
            pq.pop();
            if (d > dist[p]) continue;
            for (u32 ni = surf.firstNeighbour[p]; ni < surf.firstNeighbour[p + 1]; ++ni)
            {
                const u32 nb = surf.neighbour[ni];
                const f32 nd = d + (surf.place[p] - surf.place[nb]).length();
                if (nd < dist[nb]) { dist[nb] = nd; pq.push({ nd, nb }); }
            }
        }
        f32 maxGeo = 0.0f;
        for (const f32 d : dist) if (d < 1e8f) maxGeo = (std::max)(maxGeo, d);
        const f32 rampLen = std::clamp(maxGeo * 0.18f, 0.04f, 0.15f);

        for (usize i = 0; i < vCount; ++i)
        {
            const u32 pl = surf.placeOf[i];
            const bool onCut = i < cutBoundary.size() && cutBoundary[i] != 0u;
            if (onCut || pinnedPlace[pl])
            {
                outFreedom[i]   = 0.0f;
                outStiffness[i] = 1.0f;
            }
            else
            {
                const f32 geoRamp = dist[pl] < 1e8f ? smoothstep(0.0f, rampLen, dist[pl]) : 1.0f;
                const f32 boneRamp = hasGarmentBones ? smoothstep(0.15f, 0.85f, garmentW[i]) : 1.0f;
                outFreedom[i] = std::clamp(hasGarmentBones ? (std::min)(geoRamp, (std::max)(boneRamp, geoRamp * 0.5f)) : geoRamp, 0.0f, 1.0f);
                // Slightly stiffer near the anchor, softer toward the hem for crisp folds
                outStiffness[i] = 1.0f - 0.25f * outFreedom[i];
            }
        }

        // Overlay saved position-keyed recipe paint (survives re-import with different vertex order!).
        if (!recipe.paint.empty())
        {
            PositionIndex idx;
            idx.reserve(recipe.paint.size());
            std::vector<u32> pointOf;
            for (u32 i = 0; i < recipe.paint.size(); ++i)
                if (idx.add(recipe.paint[i].position) == pointOf.size()) pointOf.push_back(i);

            for (usize i = 0; i < vCount; ++i)
            {
                const bool onCut = i < cutBoundary.size() && cutBoundary[i] != 0u;
                const u32 hit = idx.find(clothMesh.vertices[i].position, PositionIndex::kTol);
                if (hit == ~0u) continue;
                const GarmentPaintPoint& pt = recipe.paint[pointOf[hit]];
                outFreedom[i]      = onCut ? 0.0f : std::clamp(pt.freedom, 0.0f, 1.0f);  // cut boundary ALWAYS stays pinned (0 mm seam)
                outStiffness[i]    = std::clamp(pt.stiffness, 0.0f, 1.0f);
                outBodyDistance[i] = std::clamp(pt.bodyDistance, 0.0f, 0.5f);
            }
        }
    }

    void captureGarmentPaint(GarmentRecipe& recipe, std::span<const Vertex> vertices,
                             std::span<const f32> freedom, std::span<const f32> stiffness, std::span<const f32> bodyDistance,
                             std::span<const f32> baseFreedom, std::span<const f32> baseStiffness, std::span<const f32> baseBodyDistance)
    {
        recipe.paint.clear();
        if (vertices.empty()) return;
        const bool hasBase = baseFreedom.size() == vertices.size() &&
                             baseStiffness.size() == vertices.size() &&
                             baseBodyDistance.size() == vertices.size();
        constexpr f32 kTol     = 1.0f / 128.0f;
        constexpr f32 kDistTol = kMaxPaintedBodyDistance / 128.0f;

        PositionIndex idx;
        idx.reserve(vertices.size());
        for (usize i = 0; i < vertices.size(); ++i)
        {
            const f32 fv = i < freedom.size() ? std::clamp(freedom[i], 0.0f, 1.0f) : 0.0f;
            const f32 sv = i < stiffness.size() ? std::clamp(stiffness[i], 0.0f, 1.0f) : 1.0f;
            const f32 dv = i < bodyDistance.size() ? std::clamp(bodyDistance[i], 0.0f, 0.5f) : recipe.margin;
            if (hasBase)
            {
                const bool changed = std::abs(fv - baseFreedom[i]) > kTol ||
                                     std::abs(sv - baseStiffness[i]) > kTol ||
                                     std::abs(dv - baseBodyDistance[i]) > kDistTol;
                if (!changed) continue;
            }
            if (idx.add(vertices[i].position) < recipe.paint.size()) continue;
            GarmentPaintPoint p{};
            p.position     = vertices[i].position;
            p.freedom      = fv;
            p.stiffness    = sv;
            p.bodyDistance = dv;
            recipe.paint.push_back(p);
        }
    }

    // ---- Brush Painting (100% reuses content::WeightSurface & content::brushWeights from Rig.h!) ----------------
    bool brushGarmentChannel(const WeightSurface& surface, std::span<const Vec3> restPose, const Vec3& at,
                             f32 radius, f32 value, f32 strength, bool smooth, bool mirrored,
                             std::span<f32> channel, f32 minVal, f32 maxVal)
    {
        const usize n = channel.size();
        if (n == 0 || restPose.size() != n || surface.placeOf.size() != n || !(maxVal > minVal)) return false;

        // Map normalized [0, 1] into [0.05, 0.95] so both dummy bones always carry non-zero weight;
        // brushWeights redistributes deltas proportionally across the other non-zero bones.
        constexpr f32 kPad = 0.05f, kSpan = 1.0f - 2.0f * kPad;
        const f32 invRange = 1.0f / (maxVal - minVal);
        std::vector<SkinWeight> packed(n);
        for (usize i = 0; i < n; ++i)
        {
            const f32 t = std::clamp((channel[i] - minVal) * invRange, 0.0f, 1.0f);
            const f32 w0 = kPad + kSpan * t;
            packed[i] = {};
            packed[i].joints[0]  = 0u; packed[i].weights[0] = w0;
            packed[i].joints[1]  = 1u; packed[i].weights[1] = 1.0f - w0;
        }

        WeightBrush wb{};
        wb.bone     = 0;
        wb.radius   = radius;
        wb.value    = kPad + kSpan * std::clamp((value - minVal) * invRange, 0.0f, 1.0f);
        wb.strength = strength;
        wb.smooth   = smooth;
        wb.mirrored = mirrored;

        if (!brushWeights(surface, scalarBrushSkeleton(), scalarBrushMirror(), restPose, at, wb, packed))
            return false;

        for (usize i = 0; i < n; ++i)
        {
            f32 w0 = 0.0f;
            for (u32 k = 0; k < 4; ++k) if (packed[i].joints[k] == 0u) w0 += packed[i].weights[k];
            const f32 t = std::clamp((w0 - kPad) / kSpan, 0.0f, 1.0f);
            channel[i] = minVal + t * (maxVal - minVal);
        }
        return true;
    }

    // ---- Body distance paint packing ----------------------------------------------------------------------------
    std::string packBodyDistancePaint(std::span<const f32> meters)
    {
        std::vector<f32> norm(meters.size());
        for (usize i = 0; i < meters.size(); ++i)
            norm[i] = std::clamp(meters[i] / kMaxPaintedBodyDistance, 0.0f, 1.0f);
        return world::packClothPaint(norm);
    }

    std::vector<f32> unpackBodyDistancePaint(const std::string& paint, usize vertices)
    {
        std::vector<f32> norm = world::unpackClothPaint(paint, vertices);
        for (f32& v : norm) v *= kMaxPaintedBodyDistance;
        return norm;
    }

    // ---- Applying / Reverting a Garment Recipe on an Entity -----------------------------------------------------
    AppliedGarment applyGarmentToEntity(world::Scene& scene, AssetDatabase& assets, ecs::EntityId entity,
                                        const GarmentRecipe& recipe, ecs::EntityId reuseClothEntity)
    {
        AppliedGarment out{};
        if (!scene.isValid(entity)) { out.error = "invalid entity"; return out; }
        auto& reg = scene.registry();
        auto* mr = reg.tryGet<world::MeshRendererComponent>(entity);
        auto* sk = reg.tryGet<world::SkinnedMeshComponent>(entity);
        if (!mr) { out.error = "entity has no MeshRendererComponent"; return out; }

        const u64 srcMeshId = !recipe.sourceMesh.empty() ? AssetDatabase::idFromPath(recipe.sourceMesh) : mr->mesh.id;
        const MeshAsset* srcMesh = assets.mesh(srcMeshId ? srcMeshId : mr->mesh.id);
        if (!srcMesh || srcMesh->cpuVertices.empty()) { out.error = "source mesh not found"; return out; }

        const SkeletonAsset* skel = sk ? assets.skeleton(sk->skeleton.id) : (!recipe.skeleton.empty() ? assets.skeleton(AssetDatabase::idFromPath(recipe.skeleton)) : nullptr);
        const RigAsset* rig = skel ? assets.rig(skel->id) : nullptr;
        const MaterialAsset* mat = assets.material(mr->material.id);

        std::vector<u8> vertSel, triSel;
        selectGarmentTriangles(*srcMesh, skel, rig, recipe, mat ? mat->name : std::string_view{}, vertSel, triSel);
        SplitGarmentResult split = splitGarmentMesh(*srcMesh, triSel);
        if (split.clothMesh.indices.empty()) { out.error = "selection matched 0 triangles"; return out; }

        std::vector<f32> freedom, stiffness, bodyDist;
        computeGarmentPaint(split.clothMesh, skel, rig, recipe, split.cutBoundary, freedom, stiffness, bodyDist);

        auto configureCloth = [&](ecs::EntityId target) {
            auto& cc = reg.has<world::ClothComponent>(target) ? reg.get<world::ClothComponent>(target) : reg.emplace<world::ClothComponent>(target);
            const std::string newPaint = world::packClothPaint(freedom);
            const std::string newStiff = world::packClothPaint(stiffness);
            const std::string newDist  = packBodyDistancePaint(bodyDist);
            if (cc.paint != newPaint || cc.stiffnessPaint != newStiff || cc.distancePaint != newDist)
            {
                cc.paint          = newPaint;
                cc.stiffnessPaint = newStiff;
                cc.distancePaint  = newDist;
                ++cc.paintRevision;
            }
            cc.garment           = recipe.path;
            applyGarmentPhysics(cc, recipe);
            cc.enabled           = true;

            if (recipe.fallback == GarmentFallbackMode::DynamicBones && skel && !skel->bones.empty())
            {
                std::vector<std::string> roots = recipe.bones;
                if (roots.empty()) roots = detectGarmentBones(*skel, *srcMesh);
                if (!roots.empty() && !reg.has<world::DynamicBonesComponent>(target))
                {
                    auto& db = reg.emplace<world::DynamicBonesComponent>(target);
                    anim::DynamicBoneGroup g{};
                    g.name = recipe.name.empty() ? "Garment" : recipe.name;
                    anim::applyDynamicBonePreset(g, anim::DynamicBonePreset::Coat);
                    g.roots       = roots;
                    g.tieSideways = roots.size() >= 2;
                    g.bodyMargin  = recipe.margin;
                    db.groups = anim::serializeDynamicBoneGroups(std::span(&g, 1));
                }
            }
        };

        if (!split.split)
        {
            mr->garmentBody = 0;
            configureCloth(entity);
            out.clothEntity = entity;
            out.clothMeshId = srcMesh->id;
            out.split       = false;
            return out;
        }

        u64 h = 14695981039346656037ull;
        mixHash(h, srcMesh->id);
        mixHash(h, srcMesh->revision);
        mixStr(h, recipe.name);
        mixHash(h, static_cast<u64>(split.clothMesh.indices.size()));
        for (const u32 idx : split.clothMesh.indices) mixHash(h, idx);

        const std::string bodyPath  = std::format("derived://garment/{:016x}/body", h);
        const std::string clothPath = std::format("derived://garment/{:016x}/cloth", h);
        u64 bodyId  = AssetDatabase::idFromPath(bodyPath);
        u64 clothId = AssetDatabase::idFromPath(clothPath);
        if (!assets.mesh(bodyId))  bodyId  = assets.addMesh(bodyPath, srcMesh->name + " (Body)", std::move(split.remainderMesh), false);
        if (!assets.mesh(clothId)) clothId = assets.addMesh(clothPath, (recipe.name.empty() ? srcMesh->name : recipe.name) + " (Cloth)", std::move(split.clothMesh), false);

        mr->garmentBody = bodyId;  // body displays remainder mesh (independent of Equipment's mr->shown!) while original mr->mesh.id stays intact!

        const std::string childName = (recipe.name.empty() ? scene.name(entity) : recipe.name) + " (Cloth)";
        ecs::EntityId clothEnt = (scene.isValid(reuseClothEntity) && reuseClothEntity != entity && scene.parentOf(reuseClothEntity) == entity)
                                 ? reuseClothEntity : ecs::kNullEntity;
        if (!scene.isValid(clothEnt))
        {
            for (const ecs::EntityId c : scene.childrenOf(entity))
                if (scene.name(c) == childName && reg.has<world::ClothComponent>(c)) { clothEnt = c; break; }
        }
        if (!scene.isValid(clothEnt)) clothEnt = scene.createEntity(childName, entity);

        const u64 srcMatId = mr->material.id;
        const bool srcCastShadows = mr->castShadows;
        const bool hasSk = sk != nullptr;
        const AssetRef skSkeleton = hasSk ? sk->skeleton : AssetRef{};
        const AssetRef skClip = hasSk ? sk->clip : AssetRef{};
        const bool skUseGraph = hasSk ? sk->useAnimGraph : false;
        const bool skPlaying = hasSk ? sk->playing : false;
        const std::shared_ptr<const anim::Pose> skGivenPose = hasSk ? sk->givenPose : nullptr;

        auto& cmr = reg.has<world::MeshRendererComponent>(clothEnt) ? reg.get<world::MeshRendererComponent>(clothEnt) : reg.emplace<world::MeshRendererComponent>(clothEnt);
        cmr.mesh.id     = clothId;
        cmr.material.id = srcMatId;
        cmr.castShadows = srcCastShadows;
        cmr.visible     = true;
        if (hasSk)
        {
            auto& csk = reg.has<world::SkinnedMeshComponent>(clothEnt) ? reg.get<world::SkinnedMeshComponent>(clothEnt) : reg.emplace<world::SkinnedMeshComponent>(clothEnt);
            csk.skeleton     = skSkeleton;
            csk.clip         = skClip;
            csk.useAnimGraph = skUseGraph;
            csk.playing      = skPlaying;
            csk.givenPose    = skGivenPose;
        }
        configureCloth(clothEnt);

        out.clothEntity     = clothEnt;
        out.clothMeshId     = clothId;
        out.remainderMeshId = bodyId;
        out.split           = true;
        return out;
    }

    void revertGarmentOnEntity(world::Scene& scene, ecs::EntityId entity)
    {
        if (!scene.isValid(entity)) return;
        auto& reg = scene.registry();
        if (auto* mr = reg.tryGet<world::MeshRendererComponent>(entity)) mr->garmentBody = 0;
        if (reg.has<world::ClothComponent>(entity)) reg.remove<world::ClothComponent>(entity);
        if (auto* db = reg.tryGet<world::DynamicBonesComponent>(entity)) db->suppressedByCloth = false;
        std::vector<ecs::EntityId> toRemove;
        for (const ecs::EntityId c : scene.childrenOf(entity))
            if (reg.has<world::ClothComponent>(c) && (scene.name(c).ends_with(" (Cloth)") || !reg.get<world::ClothComponent>(c).garment.empty()))
                toRemove.push_back(c);
        for (const ecs::EntityId c : toRemove) scene.destroyEntity(c);
    }

    void syncSceneGarments(world::Scene& scene, AssetDatabase& assets, ecs::EntityId within)
    {
        auto& reg = scene.registry();
        // Reset garmentBody first so deleted/undone cloth children NEVER leave a permanent hole in the body mesh.
        std::vector<ecs::EntityId> clothEntities;
        const auto visit = [&](ecs::EntityId e) {
            if (auto* mr = reg.tryGet<world::MeshRendererComponent>(e)) mr->garmentBody = 0;
            if (reg.has<world::ClothComponent>(e)) clothEntities.push_back(e);
        };
        if (scene.isValid(within))
        {
            std::vector<ecs::EntityId> open{ within };
            while (!open.empty())
            {
                const ecs::EntityId e = open.back();
                open.pop_back();
                visit(e);
                for (const ecs::EntityId c : scene.childrenOf(e)) open.push_back(c);
            }
        }
        else
        {
            reg.each<world::MeshRendererComponent>([](ecs::EntityId, world::MeshRendererComponent& mr) { mr.garmentBody = 0; });
            reg.each<world::ClothComponent>([&](ecs::EntityId e, const world::ClothComponent&) { clothEntities.push_back(e); });
        }

        for (const ecs::EntityId e : clothEntities)
        {
            if (!scene.isValid(e) || !reg.has<world::ClothComponent>(e)) continue;
            const auto& cc = reg.get<world::ClothComponent>(e);
            const auto* mr = reg.tryGet<world::MeshRendererComponent>(e);
            if (!mr) continue;
            const MeshAsset* cm = assets.mesh(mr->mesh.id);
            const std::string meshPath = cm ? cm->path : assets.pathOf(mr->mesh.id);
            const ecs::EntityId parent = scene.parentOf(e);
            const auto* pmr = scene.isValid(parent) ? reg.tryGet<world::MeshRendererComponent>(parent) : nullptr;

            // Recipe is the single source of truth whenever ClothComponent::garment points to a loaded recipe.
            if (!cc.garment.empty())
            {
                if (const GarmentRecipe* r = assets.garment(AssetDatabase::idFromPath(cc.garment)))
                {
                    const u64 srcId = !r->sourceMesh.empty() ? AssetDatabase::idFromPath(r->sourceMesh) : 0ull;
                    const bool isSplitChild = pmr != nullptr &&
                        (meshPath.starts_with("derived://garment/") ||
                         (!cm && mr->mesh.id != srcId) ||
                         (srcId != 0 && pmr->mesh.id == srcId && mr->mesh.id != srcId));
                    const bool wasEnabled = cc.enabled;
                    const AppliedGarment app = isSplitChild
                        ? applyGarmentToEntity(scene, assets, parent, *r, e)
                        : applyGarmentToEntity(scene, assets, e, *r, e);
                    if (app.error.empty() && scene.isValid(app.clothEntity) && reg.has<world::ClothComponent>(app.clothEntity))
                        reg.get<world::ClothComponent>(app.clothEntity).enabled = wasEnabled;
                    continue;
                }
            }

            if (meshPath.starts_with("derived://garment/") && meshPath.ends_with("/cloth"))
            {
                const std::string bodyPath = meshPath.substr(0, meshPath.size() - 5) + "body";
                const u64 bodyId = AssetDatabase::idFromPath(bodyPath);
                if (assets.mesh(bodyId) && scene.isValid(parent))
                    if (auto* parentMr = reg.tryGet<world::MeshRendererComponent>(parent))
                        parentMr->garmentBody = bodyId;
            }
        }
    }

    void applyGarmentPhysics(world::ClothComponent& cloth, const GarmentRecipe& recipe)
    {
        cloth.layer             = recipe.layer;
        cloth.layerGap          = recipe.layerGap;
        cloth.lodDistance       = recipe.lodDistance;
        cloth.lodTransition     = recipe.lodTransition;
        cloth.fallbackMode      = static_cast<i32>(recipe.fallback);
        cloth.useProxy          = recipe.useProxy;
        cloth.proxyMaxParticles = static_cast<i32>(recipe.proxyMaxParticles);
        cloth.maxDistance       = recipe.maxDistance;
        cloth.stretchStiffness  = recipe.stretchStiffness;
        cloth.bendStiffness     = recipe.bendStiffness;
        cloth.damping           = recipe.damping;
        cloth.airDrag           = recipe.airDrag;
        cloth.windStrength      = recipe.windStrength;
        cloth.gravity           = recipe.gravity;
        cloth.thickness         = recipe.thickness;
        cloth.margin            = recipe.margin;
        cloth.friction          = recipe.friction;
        cloth.backstop          = recipe.backstop;
        cloth.steps             = recipe.steps;
    }

    void applyFabric(GarmentRecipe& r, GarmentFabric fabric)
    {
        // A swinging foot throws the hem at 3 to 5 m/s, enough to fly half a metre up. Damping against the pose takes that speed, weight brings
        // the hem down again in spite of it. Measured on the hero coat, walking: hem 48 cm above its pose with 0.5 / 1.25, 14 cm with 12 / 3.
        struct Fabric { f32 stretch, bend, damping, drag, thickness, wind, gravity, friction; };
        static constexpr Fabric kFabrics[] = {
            { 0.95f, 0.25f,  1.5f, 5.00f, 1.5f, 0.80f, 1.0f, 0.10f },   // silk: light, taken along by the air
            { 0.98f, 0.55f,  5.0f, 1.80f, 2.5f, 0.45f, 1.5f, 0.15f },
            { 1.00f, 0.60f, 12.0f, 0.55f, 3.5f, 0.25f, 3.0f, 0.05f },   // lined: slides over the knees
            { 1.00f, 0.92f, 12.0f, 0.40f, 5.0f, 0.20f, 3.0f, 0.10f },
        };
        const Fabric& f    = kFabrics[static_cast<usize>(fabric)];
        r.stretchStiffness = f.stretch;
        r.bendStiffness    = f.bend;
        r.damping          = f.damping;
        r.airDrag          = f.drag;
        r.thickness        = f.thickness;
        r.windStrength     = f.wind;
        r.gravity          = f.gravity;
        r.friction         = f.friction;
    }

    AppliedGarment convertHeroCoatToCloth(world::Scene& scene, AssetDatabase& assets, ecs::EntityId coatEntity, i32 layer, f32 lodDistance)
    {
        if (!scene.isValid(coatEntity)) return { ecs::kNullEntity, 0, 0, false, "invalid coat entity" };
        auto& reg = scene.registry();
        const auto* mr = reg.tryGet<world::MeshRendererComponent>(coatEntity);
        const auto* sk = reg.tryGet<world::SkinnedMeshComponent>(coatEntity);
        if (!mr || !sk) return { ecs::kNullEntity, 0, 0, false, "coat missing MeshRenderer or SkinnedMesh" };

        GarmentRecipe r{};
        r.name          = "Hero Coat";
        r.path          = std::string(kGarmentFolder) + "Hero Coat.achgarment";
        r.sourceMesh    = assets.pathOf(mr->mesh.id);
        r.skeleton      = assets.pathOf(sk->skeleton.id);
        r.selectionMode = GarmentSelectionMode::WholeMesh;
        r.bones         = { "CoatFR_1", "CoatR_1", "CoatBR_1", "CoatBackR_1", "CoatBackL_1", "CoatBL_1", "CoatL_1", "CoatFL_1" };
        r.layer         = layer;
        r.lodDistance   = lodDistance;
        r.fallback      = GarmentFallbackMode::DynamicBones;
        applyFabric(r, GarmentFabric::Coat);
        r.margin        = 0.028f;  // clears legs and fur without inflating the hands into coat-scooping balloons
        (void)assets.setGarment(r);
        return applyGarmentToEntity(scene, assets, coatEntity, r);
    }

    // ---- Synthetic combined Body+Skirt mesh for seamless split testing ------------------------------------------
    MeshData makeCombinedTunicTestMesh(const SkeletonAsset& skeleton, u32 cols, u32 rows)
    {
        MeshData m{};
        const u32 hipsBone = static_cast<u32>((std::max)(0, skeleton.findBone("Hips")));
        const i32 coatFirst = skeleton.findBone("CoatFR_1");
        const u32 skirtBone = coatFirst >= 0 ? static_cast<u32>(coatFirst) : (skeleton.bones.size() > 1 ? 1u : 0u);
        const u32 stride = cols + 1;
        // Cylinder from y = 1.30 (upper chest, trunk-weighted) down to y = 0.30 (hem, skirt-weighted), cut at y = 0.80.
        for (u32 r = 0; r <= rows; ++r)
        {
            const f32 v = static_cast<f32>(r) / static_cast<f32>(rows);
            const f32 y = 1.30f - v * 1.0f;
            const f32 rad = 0.15f + 0.06f * (std::max)(0.0f, v - 0.5f);
            for (u32 c = 0; c <= cols; ++c)
            {
                const u32 turn = (c == cols) ? 0u : c;
                const f32 ang = (static_cast<f32>(turn) / static_cast<f32>(cols)) * kTwoPi;
                const Vec3 n{ std::sin(ang), 0.0f, std::cos(ang) };
                Vertex vx{};
                vx.position = { n.x * rad, y, n.z * rad };
                vx.normal   = n;
                vx.tangent  = { std::cos(ang), 0.0f, -std::sin(ang), 1.0f };
                vx.uv       = { static_cast<f32>(c) / static_cast<f32>(cols), v };
                m.vertices.push_back(vx);

                SkinWeight sw{};
                const f32 skW = smoothstep(0.45f, 0.60f, v);
                sw.joints[0] = hipsBone;  sw.weights[0] = 1.0f - skW;
                sw.joints[1] = skirtBone; sw.weights[1] = skW;
                m.skinWeights.push_back(sw);
            }
        }
        for (u32 r = 0; r < rows; ++r)
            for (u32 c = 0; c < cols; ++c)
            {
                const u32 a = r * stride + c, b = a + 1, d = a + stride, e = d + 1;
                m.indices.insert(m.indices.end(), { a, d, b, b, d, e });
            }
        return m;
    }
}
