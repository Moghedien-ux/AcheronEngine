#include <Acheron/World/Combat.h>
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/World/Components.h>
#include <Acheron/World/Fur.h>
#include <Acheron/World/Scene.h>
#include <algorithm>
#include <bit>
#include <charconv>
#include <chrono>
#include <cstring>
#include <format>
#include <future>
#include <unordered_map>

// T23.3: clothes and armour hide the body below them. What nobody can see is taken out of the mesh, once per outfit: it costs no triangles, no
// fur and no shadows, and it cannot come through the cloth. The body itself stays whole for everything but the picture.

namespace acheron::world
{
    using content::AssetDatabase;
    using content::MeshAsset;
    using ecs::EntityId;

    namespace
    {
        constexpr std::string_view kPrefix = "derived://covered/";

        struct Piece { u64 mesh{ 0 }; f32 depth{ 0.0f }; const content::RigGroup* hides{ nullptr }; };
        struct Outfit
        {
            std::string path;
            const AssetDatabase* assets{ nullptr };
            u64 body{ 0 };
            u64 shown{ 0 };       // 0 = the whole body
            bool done{ false };
            f32 mainMs{ 0.0f };   // what it took of the frames
            std::chrono::steady_clock::time_point since{};
            std::future<std::optional<content::MeshData>> making;
        };

        void mix(u64& h, u64 v) { h = (h ^ v) * 1099511628211ull; h ^= h >> 29; }
        void mix(u64& h, const void* d, usize n)
        {
            const u8* p = static_cast<const u8*>(d);
            for (; n >= 8; p += 8, n -= 8) { u64 v; std::memcpy(&v, p, 8); mix(h, v); }
            u64 v = 0;
            std::memcpy(&v, p, n);
            mix(h, v);
        }
        // The same in the editor and in the packaged game, unlike ids and revisions.
        u64 contentsOf(const MeshAsset& m, bool weights)
        {
            u64 h = 14695981039346656037ull;
            for (const content::Vertex& v : m.cpuVertices) mix(h, &v.position, 12);
            mix(h, m.cpuIndices.data(), m.cpuIndices.size() * 4);
            if (weights) mix(h, m.cpuSkinWeights.data(), m.cpuSkinWeights.size() * sizeof(content::SkinWeight));
            return h;
        }
    }

    u64 bodyOfCovered(std::string_view path)
    {
        if (!path.starts_with(kPrefix)) return 0;
        path.remove_prefix(kPrefix.size());
        u64 id = 0;
        const auto [end, ec] = std::from_chars(path.data(), path.data() + (std::min<usize>)(path.size(), 16), id, 16);
        return ec == std::errc{} ? id : 0;
    }

    void updateEquipment(Scene& scene, AssetDatabase& assets, bool wait)
    {
        auto& reg = scene.registry();
        static thread_local std::vector<EntityId> had, wearers;
        for (const EntityId e : had) if (scene.isValid(e)) if (auto* m = reg.tryGet<MeshRendererComponent>(e)) m->shown = 0;
        had.clear();
        wearers.clear();
        reg.each<EquipmentComponent, SkinnedMeshComponent>([&](EntityId e, const EquipmentComponent& q, const SkinnedMeshComponent&) {
            if (!q.hideCovered && q.hides.empty()) return;
            const EntityId who = characterOf(scene, e);
            if (std::find(wearers.begin(), wearers.end(), who) == wearers.end()) wearers.push_back(who);
        });
        if (wearers.empty()) return;

        static std::unordered_map<u64, Outfit> outfits;   // by ids and revisions
        for (const EntityId who : wearers)
        {
            static thread_local std::vector<EntityId> parts, todo;
            parts.clear();
            todo.assign(1, who);
            while (!todo.empty())
            {
                const EntityId e = todo.back();
                todo.pop_back();
                if (reg.has<SkinnedMeshComponent>(e) && reg.has<MeshRendererComponent>(e)) parts.push_back(e);
                for (const EntityId c : scene.childrenOf(e)) if (!reg.has<CharacterControllerComponent>(c)) todo.push_back(c);
            }
            for (const EntityId b : parts)
            {
                if (reg.has<EquipmentComponent>(b) || reg.has<ClothComponent>(b)) continue;
                const u64 skeletonId = reg.get<SkinnedMeshComponent>(b).skeleton.id;
                const auto& bmr = reg.get<MeshRendererComponent>(b);
                const MeshAsset* body = assets.mesh(bmr.garmentBody ? bmr.garmentBody : bmr.mesh.id);
                const content::SkeletonAsset* skeleton = assets.skeleton(skeletonId);
                if (!body || !skeleton || body->cpuSkinWeights.empty()) continue;
                const content::RigAsset* rig = assets.rig(skeletonId);

                static thread_local std::vector<Piece> pieces;
                pieces.clear();
                for (const EntityId p : parts)
                {
                    const auto* q = reg.tryGet<EquipmentComponent>(p);
                    const auto& r = reg.get<MeshRendererComponent>(p);
                    if (!q || !r.visible || reg.get<SkinnedMeshComponent>(p).skeleton.id != skeletonId) continue;
                    const Piece x{ r.mesh.id, q->hideCovered ? std::clamp(q->depth, 0.0f, 0.5f) : 0.0f, rig && !q->hides.empty() ? rig->group(q->hides) : nullptr };
                    if (assets.mesh(x.mesh) && (x.depth > 0.0f || x.hides)) pieces.push_back(x);
                }
                if (pieces.empty()) continue;
                std::sort(pieces.begin(), pieces.end(), [](const Piece& x, const Piece& y) { return x.mesh != y.mesh ? x.mesh < y.mesh : x.depth < y.depth; });
                u64 key = 14695981039346656037ull;
                mix(key, reinterpret_cast<u64>(&assets)); mix(key, body->id); mix(key, body->revision);
                bool groups = false;
                for (const Piece& x : pieces) { mix(key, x.mesh); mix(key, assets.mesh(x.mesh)->revision); mix(key, std::bit_cast<u32>(x.depth)); mix(key, x.hides ? 1u : 0u); groups |= x.hides != nullptr; if (x.hides) mix(key, x.hides->name.data(), x.hides->name.size()); }
                if (groups) mix(key, rig->revision);

                Outfit& o = outfits[key];
                if (o.path.empty() || (o.done && o.shown != 0 && o.shown != kNothingShown && !assets.mesh(o.shown)))
                {
                    o = {};
                    o.since = std::chrono::steady_clock::now();
                    u64 h = contentsOf(*body, groups);
                    std::vector<std::vector<bool>> bones(pieces.size());
                    for (usize i = 0; i < pieces.size(); ++i)
                    {
                        mix(h, contentsOf(*assets.mesh(pieces[i].mesh), false));
                        mix(h, std::bit_cast<u32>(pieces[i].depth));
                        if (!pieces[i].hides) continue;
                        bones[i].assign(skeleton->bones.size(), false);
                        for (const std::string& n : pieces[i].hides->bones) if (const i32 k = skeleton->findBone(n); k >= 0) { bones[i][static_cast<usize>(k)] = true; }
                        for (usize k = 0; k < bones[i].size(); ++k) if (bones[i][k]) mix(h, k + 1);
                    }
                    o.path   = std::format("{}{:016x}-{:016x}", kPrefix, body->id, h);
                    o.assets = &assets;
                    o.body   = body->id;
                    if (const u64 id = AssetDatabase::idFromPath(o.path); assets.mesh(id)) { o.shown = id; o.done = true; }  // made before
                    else
                    {
                        MeshAsset copy{};
                        copy.cpuVertices    = body->cpuVertices;
                        copy.cpuIndices     = body->cpuIndices;
                        copy.cpuSkinWeights = body->cpuSkinWeights;
                        copy.morphs         = body->morphs;
                        copy.lods           = body->lods;
                        struct Cloth { std::vector<content::Vertex> vertices; std::vector<u32> indices; f32 depth; std::vector<bool> bones; };
                        std::vector<Cloth> cloth;
                        for (usize i = 0; i < pieces.size(); ++i)
                        {
                            const MeshAsset& m = *assets.mesh(pieces[i].mesh);
                            const usize used = m.lods.empty() ? m.cpuIndices.size() : (std::min)(m.cpuIndices.size(), static_cast<usize>(m.lods[0].indexCount));
                            cloth.push_back({ m.cpuVertices, std::vector<u32>(m.cpuIndices.begin(), m.cpuIndices.begin() + static_cast<std::ptrdiff_t>(used)), pieces[i].depth, std::move(bones[i]) });
                        }
                        o.making = std::async(std::launch::async, [copy = std::move(copy), cloth = std::move(cloth)] {
                            std::vector<content::Garment> garments;
                            for (const Cloth& c : cloth) garments.push_back({ c.vertices, c.indices, c.depth, c.bones });
                            return content::withoutCovered(copy, garments); });
                        o.mainMs = std::chrono::duration<f32, std::milli>(std::chrono::steady_clock::now() - o.since).count();
                    }
                }
                if (!o.done && (wait || o.making.wait_for(std::chrono::seconds(0)) == std::future_status::ready))
                {
                    std::optional<content::MeshData> data = o.making.get();
                    const auto t0 = std::chrono::steady_clock::now();
                    o.done = true;
                    const u32 before = body->lods.empty() ? body->indexCount : body->lods[0].indexCount, after = data ? static_cast<u32>(data->indices.size()) : before;
                    if (data) o.shown = data->indices.empty() ? kNothingShown : assets.addMesh(o.path, body->name + " (covered)", std::move(*data), false);
                    ACH_LOG_INFO("Equipment", "'{}': {} of {} triangles are hidden by {} pieces (ready after {:.0f} ms, {:.1f} + {:.1f} ms of it in the frames)", body->name, (before - after) / 3, before / 3, pieces.size(),
                        std::chrono::duration<f32, std::milli>(std::chrono::steady_clock::now() - o.since).count(), o.mainMs, std::chrono::duration<f32, std::milli>(std::chrono::steady_clock::now() - t0).count());
                }
                if (o.done && o.shown != 0) { reg.get<MeshRendererComponent>(b).shown = o.shown; had.push_back(b); }
            }
        }
    }
}
