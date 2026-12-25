// T13.6 morph targets: see Morph.h.
#include <Acheron/World/Cloth.h>
#include <Acheron/World/Morph.h>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
#include <filesystem>
#include <fstream>

namespace acheron::world
{
    namespace
    {
        std::string_view trim(std::string_view s)
        {
            while (!s.empty() && s.front() == ' ') s.remove_prefix(1);
            while (!s.empty() && s.back() == ' ') s.remove_suffix(1);
            return s;
        }
        // Calls use(name, weight) for each entry; the weight is what follows the last space.
        template <typename F> void eachAuthored(std::string_view text, F&& use)
        {
            while (!text.empty())
            {
                const usize end = text.find(';');
                const std::string_view entry = trim(text.substr(0, end));
                text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
                const usize gap = entry.rfind(' ');
                if (gap == std::string_view::npos) continue;
                f32 w = 0.0f;
                const std::string_view number = entry.substr(gap + 1);
                if (std::from_chars(number.data(), number.data() + number.size(), w).ec == std::errc{} && std::isfinite(w)) use(trim(entry.substr(0, gap)), w);
            }
        }
    }

    f32 authoredMorph(const MorphComponent& c, std::string_view name)
    {
        f32 out = 0.0f;
        eachAuthored(c.weights, [&](std::string_view n, f32 w) { if (n == name) out = w; });
        return out;
    }

    void authorMorph(MorphComponent& c, std::string_view name, f32 weight)
    {
        std::string text;
        eachAuthored(c.weights, [&](std::string_view n, f32 w) { if (n != name) text += std::format("{}{} {:.3g}", text.empty() ? "" : "; ", n, w); });
        if (std::abs(weight) > 5e-4f) text += std::format("{}{} {:.3g}", text.empty() ? "" : "; ", name, weight);
        c.weights = std::move(text);
    }

    void driveMorph(MorphComponent& c, std::string_view name, f32 weight)
    {
        const u32 hash = content::morphHash(name);
        const auto it = std::find_if(c.driven.begin(), c.driven.end(), [&](const auto& d) { return d.first == hash; });
        if (it != c.driven.end()) it->second = weight;
        else c.driven.emplace_back(hash, weight);
    }

    f32 drivenMorph(const MorphComponent& c, std::string_view name)
    {
        const u32 hash = content::morphHash(name);
        for (const auto& [h, w] : c.driven) if (h == hash) return w;
        return 0.0f;
    }

    bool morphWeights(const content::MeshAsset& mesh, const MorphComponent* set, const SkinnedMeshComponent* animated, std::vector<f32>& out)
    {
        out.assign(mesh.morphs.size(), 0.0f);
        const auto add = [&](u32 hash, f32 w) {
            for (usize i = 0; i < out.size(); ++i) if (content::morphHash(mesh.morphs[i].name) == hash) out[i] += w;
        };
        if (animated) for (const auto& [hash, w] : animated->morphs) add(hash, w);
        if (set && set->enabled)
        {
            eachAuthored(set->weights, [&](std::string_view n, f32 w) { add(content::morphHash(n), w); });
            for (const auto& [hash, w] : set->driven) add(hash, w);
        }
        bool any = false;
        for (f32& w : out)
        {
            w = std::isfinite(w) ? std::clamp(w, -1.0f, 2.0f) : 0.0f;
            if (std::abs(w) < 1e-4f) w = 0.0f;
            any |= w != 0.0f;
        }
        return any;
    }

    std::string checkMorphImport(content::AssetDatabase& assets)
    {
        std::vector<u8> bin;
        const auto put = [&](std::initializer_list<f32> v) { for (const f32 f : v) for (u32 k = 0; k < 4; ++k) bin.push_back(static_cast<u8>(std::bit_cast<u32>(f) >> (8 * k))); };
        put({ 0, 0, 0, 1, 0, 0, 0, 1, 0 });        // 0: a triangle
        put({ 0, 0, 0, 0, 0, 0.5f, 0, 0, 0 });     // 36: target 1, all of it
        put({ 0.25f, 0, 0 });                      // 72: target 2, the one vertex it moves
        put({ 0, 1 });                             // 84: two keys
        put({ 0, 1, 0.5f, 0 });                    // 92: their weights, target by target
        for (const i32 b : { 0, 0, 1, 0, 2, 0, 2, 0 }) bin.push_back(static_cast<u8>(b));  // 108: the triangle, and which vertex target 2 moves
        static constexpr char kDigits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::string data;
        while (bin.size() % 3) bin.push_back(0);
        for (usize i = 0; i < bin.size(); i += 3)
        {
            const u32 v = (u32{ bin[i] } << 16) | (u32{ bin[i + 1] } << 8) | bin[i + 2];
            for (const u32 s : { 18u, 12u, 6u, 0u }) data += kDigits[(v >> s) & 63u];
        }
        const std::string text = R"({"asset":{"version":"2.0"},"buffers":[{"byteLength":)" + std::to_string(bin.size()) + R"(,"uri":"data:application/octet-stream;base64,)" + data + R"("}],
"bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36},{"buffer":0,"byteOffset":36,"byteLength":36},{"buffer":0,"byteOffset":72,"byteLength":12},
{"buffer":0,"byteOffset":84,"byteLength":8},{"buffer":0,"byteOffset":92,"byteLength":16},{"buffer":0,"byteOffset":108,"byteLength":8}],
"accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3"},{"bufferView":1,"componentType":5126,"count":3,"type":"VEC3"},
{"componentType":5126,"count":3,"type":"VEC3","sparse":{"count":1,"indices":{"bufferView":5,"byteOffset":6,"componentType":5123},"values":{"bufferView":2}}},
{"bufferView":3,"componentType":5126,"count":2,"type":"SCALAR"},{"bufferView":4,"componentType":5126,"count":4,"type":"SCALAR"},{"bufferView":5,"componentType":5123,"count":3,"type":"SCALAR"}],
"meshes":[{"extras":{"targetNames":["Lift","Slide"]},"primitives":[{"attributes":{"POSITION":0},"indices":5,"targets":[{"POSITION":1},{"POSITION":2}]}]}],
"nodes":[{"mesh":0}],"scenes":[{"nodes":[0]}],"scene":0,
"animations":[{"samplers":[{"input":3,"output":4}],"channels":[{"sampler":0,"target":{"node":0,"path":"weights"}}]}]})";
        const std::filesystem::path file = std::filesystem::temp_directory_path() / "acheron_morph_selftest.gltf";
        if (std::ofstream out(file, std::ios::binary); !(out << text)) return "cannot write " + file.string();
        const content::ImportedScene s = assets.importGltf(file.string());
        std::error_code ignored;
        std::filesystem::remove(file, ignored);
        if (!s.ok) return "import failed: " + s.error;
        const content::MeshAsset* mesh = assets.mesh(content::AssetDatabase::idFromPath(file.string() + "#mesh0/0"));
        if (!mesh || mesh->morphs.size() != 2 || mesh->morphs[0].name != "Lift" || mesh->morphs[1].name != "Slide") return "the targets are missing";
        const auto delta = [&](u32 t, u32 v) { for (const auto& d : mesh->morphs[t].deltas) if (d.vertex == v) return d.position; return Vec3{}; };
        if ((delta(0, 1) - Vec3{ 0, 0, -0.5f }).length() > 1e-6f || (delta(1, 2) - Vec3{ 0.25f, 0, 0 }).length() > 1e-6f || delta(1, 0).length() > 0.0f) return "a target moves the wrong way";
        const content::AnimClipAsset* clip = s.animClips.empty() ? nullptr : assets.animClip(s.animClips[0]);
        if (!clip || clip->morphs.size() != 2) return "the clip has no weights";
        const auto& a = clip->morphs[0].keys;
        const auto& b = clip->morphs[1].keys;
        if (a.size() != 2 || b.size() != 2 || a[0].value != 0.0f || a[1].value != 0.5f || b[0].value != 1.0f || b[1].value != 0.0f) return "the clip moves the wrong targets";
        return {};
    }

    std::string checkMorphs()
    {
        MorphComponent c{};
        authorMorph(c, "Smile", 0.5f);
        authorMorph(c, "Blink L", 1.0f);
        authorMorph(c, "Smile", 0.25f);
        authorMorph(c, "Frown", 0.0f);
        if (authoredMorph(c, "Smile") != 0.25f || authoredMorph(c, "Blink L") != 1.0f || authoredMorph(c, "Frown") != 0.0f) return "weights are not read back: " + c.weights;
        driveMorph(c, "Smile", 0.5f);
        content::MeshAsset mesh{};
        for (const char* n : { "Blink L", "Smile", "Brow Up" }) mesh.morphs.push_back({ n, {} });
        SkinnedMeshComponent sk{};
        sk.morphs = { { content::morphHash("Brow Up"), 0.125f }, { content::morphHash("Smile"), 0.25f }, { content::morphHash("Nobody"), 1.0f } };
        std::vector<f32> w;
        if (!morphWeights(mesh, &c, &sk, w) || w != std::vector<f32>{ 1.0f, 1.0f, 0.125f }) return "weights are not added up";
        c.enabled = false;
        sk.morphs.clear();
        if (morphWeights(mesh, &c, &sk, w)) return "a component that is off still moves the mesh";

        // A sheet turned by 30 degrees about its upper edge: every normal turns by that much, both sides of it.
        content::MeshData m = makeClothSheet(1.0f, 1.0f, 8, 8);
        content::MorphTarget t{ "Turn", {} };
        const f32 cs = std::cos(kPi / 6.0f), sn = std::sin(kPi / 6.0f);
        for (u32 i = 0; i < 81; ++i)
        {
            const Vec3& p = m.vertices[i].position;
            if (p.y < -1e-6f) t.deltas.push_back({ i, Vec3{ p.x, p.y * cs, p.y * sn } - p, {} });
        }
        m.indices.resize(8 * 8 * 6);  // one side: the other lies at the same places
        m.vertices.resize(81);
        m.morphs.push_back(std::move(t));
        content::computeMorphNormals(m);
        if (m.morphs[0].deltas.size() != 81) return "not every normal turned";
        for (const auto& d : m.morphs[0].deltas)
            if ((m.vertices[d.vertex].normal + d.normal - Vec3{ 0.0f, -sn, cs }).length() > 1e-3f) return "a normal turned the wrong way";
        return {};
    }
}
