#include <Acheron/World/Prefab.h>
#include <Acheron/Core/JsonWriter.h>
#include <Acheron/Core/Logger.h>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace acheron::world
{
    using namespace content;

    namespace
    {
        void markPrefabSubtree(Scene& scene, ecs::EntityId e, u64 prefabId, bool isRoot)
        {
            if (!scene.isValid(e)) return;
            auto& pc = scene.registry().has<PrefabComponent>(e)
                     ? scene.registry().get<PrefabComponent>(e)
                     : scene.registry().emplace<PrefabComponent>(e);
            pc.prefab.id  = prefabId;
            pc.isRoot     = isRoot;
            pc.sourceUuid = scene.uuid(e);
            for (ecs::EntityId c : scene.childrenOf(e)) markPrefabSubtree(scene, c, prefabId, false);
        }

        void removePrefabSubtree(Scene& scene, ecs::EntityId e)
        {
            if (!scene.isValid(e)) return;
            if (scene.registry().has<PrefabComponent>(e)) scene.registry().remove<PrefabComponent>(e);
            for (ecs::EntityId c : scene.childrenOf(e)) removePrefabSubtree(scene, c);
        }

        std::string buildPrefabJson(const Scene& scene, ecs::EntityId root, const AssetDatabase& assets, const std::string& name)
        {
            JsonValue::Object doc;
            doc["format"]  = JsonValue(std::string("AcheronPrefab"));
            doc["version"] = JsonValue(1.0);
            doc["name"]    = JsonValue(name);
            doc["root"]    = scene.serializeEntity(root, &assets.resolver());
            return json::write(JsonValue(std::move(doc)), true);
        }
    }

    BuiltinPrefabIds registerBuiltinPrefabs(AssetDatabase& assets)
    {
        BuiltinPrefabIds ids{};

        // The same ids in every run: a patch (T26.14) compares what is packaged.
        // 1. Torch Pillar (stone pillar + warm point light + fire particles + campfire spatial audio)
        {
            Scene tmp;
            const ecs::EntityId root = tmp.createEntity("Torch Pillar", ecs::kNullEntity, 0xAC01);
            {
                auto& mr = tmp.registry().emplace<MeshRendererComponent>(root);
                mr.mesh.id     = assets.cube;
                mr.material.id = assets.resolve("builtin://material/Rough Stone", reflect::AssetKind::Material);
                tmp.transform(root).position = { 0, 1.5f, 0 };
                tmp.transform(root).scale    = { 0.7f, 3.0f, 0.7f };
                auto& col = tmp.registry().emplace<ColliderComponent>(root);
                col.shape       = ColliderShape::Box;
                col.halfExtents = { 0.5f, 0.5f, 0.5f };
            }
            const ecs::EntityId flame = tmp.createEntity("Flame", root, 0xAC02);
            tmp.transform(flame).position = { 0.0f, 0.58f, 0.0f };
            tmp.transform(flame).scale    = { 1.4f, 0.33f, 1.4f };
            {
                // T9.1: the light sits 0.6 m up inside the fire plume (0.84 m above the pillar top) instead of at the
                // emitter (0.24 m above it). With local-light shadows the pillar's own top shades the ground within
                // r = 0.35 * h / (h - 3) of its axis: 4.7 m at the emitter (the warm ground pool vanished), 1.6 m here.
                const ecs::EntityId flameLight = tmp.createEntity("Flame Light", flame, 0xAC03);
                tmp.transform(flameLight).position = { 0.0f, 0.6f / 0.99f, 0.0f };  // Flame's world y scale = 3 * 0.33
                auto& l = tmp.registry().emplace<LightComponent>(flameLight);
                l.type      = LightType::Point;
                l.color     = { 1.0f, 0.55f, 0.18f };
                l.intensity = 28.0f;
                l.range     = 10.0f;

                auto& pe = tmp.registry().emplace<ParticleEmitterComponent>(flame);
                pe.emissionRate      = 85.0f;
                pe.lifetimeMin       = 0.7f;
                pe.lifetimeMax       = 1.4f;
                pe.sizeStart         = 0.14f;
                pe.sizeEnd           = 0.02f;
                pe.colorStart        = { 1.0f, 0.72f, 0.22f };
                pe.colorEnd          = { 0.9f, 0.18f, 0.04f };
                pe.emissiveIntensity = 5.0f;
                pe.gravity           = { 0.0f, 2.2f, 0.0f };
                pe.curlNoiseStrength = 0.8f;

                auto& au = tmp.registry().emplace<AudioSourceComponent>(flame);
                au.clip.id     = AssetDatabase::idFromPath("builtin://audio/campfire");
                au.volume      = 0.65f;
                au.minDistance = 1.5f;
                au.maxDistance = 24.0f;
            }
            tmp.updateTransforms();

            PrefabAsset pf{};
            pf.name = "Torch Pillar";
            pf.json = buildPrefabJson(tmp, root, assets, pf.name);
            ids.torchPillar = assets.addPrefab("builtin://prefab/torch_pillar", std::move(pf));
        }

        // 2. Physics Crate (rigid body + box collider + copper trim)
        {
            Scene tmp;
            const ecs::EntityId root = tmp.createEntity("Physics Crate", ecs::kNullEntity, 0xAC04);
            auto& mr = tmp.registry().emplace<MeshRendererComponent>(root);
            mr.mesh.id     = assets.cube;
            mr.material.id = assets.resolve("builtin://material/Copper", reflect::AssetKind::Material);
            auto& rb = tmp.registry().emplace<RigidBodyComponent>(root);
            rb.mass        = 2.0f;
            rb.restitution = 0.35f;
            auto& col = tmp.registry().emplace<ColliderComponent>(root);
            col.shape       = ColliderShape::Box;
            col.halfExtents = { 0.5f, 0.5f, 0.5f };
            tmp.updateTransforms();

            PrefabAsset pf{};
            pf.name = "Physics Crate";
            pf.json = buildPrefabJson(tmp, root, assets, pf.name);
            ids.physicsCrate = assets.addPrefab("builtin://prefab/physics_crate", std::move(pf));
        }

        return ids;
    }

    u64 loadPrefabFile(AssetDatabase& assets, const std::string& diskPath)
    {
        std::ifstream f(diskPath, std::ios::binary);
        if (!f) return 0;
        std::stringstream ss;
        ss << f.rdbuf();
        const std::string text = ss.str();
        auto parsed = JsonValue::parse(text);
        if (!parsed || (*parsed)["format"].asString() != "AcheronPrefab") return 0;

        PrefabAsset pf{};
        const std::string& jsonName = (*parsed)["name"].asString();
        pf.name     = jsonName.empty() ? std::filesystem::path(diskPath).stem().string() : jsonName;
        pf.filePath = diskPath;
        pf.json     = text;
        return assets.addPrefab(diskPath, std::move(pf));
    }

    u64 createPrefabFromEntity(Scene& scene, ecs::EntityId entity, AssetDatabase& assets,
                               const std::string& name, const std::string& optionalDiskPath)
    {
        if (!scene.isValid(entity)) return 0;
        const std::string path = optionalDiskPath.empty() ? std::format("project://prefabs/{}", name) : optionalDiskPath;

        // Serialize clean subtree (temporarily remove PrefabComponent if already present so the template stays clean)
        PrefabAsset pf{};
        pf.name     = name;
        pf.filePath = optionalDiskPath;
        pf.json     = buildPrefabJson(scene, entity, assets, name);

        if (!optionalDiskPath.empty())
        {
            std::ofstream out(optionalDiskPath, std::ios::binary | std::ios::trunc);
            if (out) out.write(pf.json.data(), static_cast<std::streamsize>(pf.json.size()));
        }

        const u64 id = assets.addPrefab(path, std::move(pf));
        markPrefabSubtree(scene, entity, id, true);
        ACH_LOG_INFO("Prefab", "Created prefab '{}' ({})", name, path);
        return id;
    }

    ecs::EntityId instantiatePrefab(Scene& scene, AssetDatabase& assets, u64 prefabId,
                                    const DVec3& worldPos, ecs::EntityId parent)
    {
        const PrefabAsset* pf = assets.prefab(prefabId);
        if (!pf) return ecs::kNullEntity;

        auto parsed = JsonValue::parse(pf->json);
        if (!parsed) return ecs::kNullEntity;
        const JsonValue& rootJson = (*parsed)["root"];
        if (!rootJson.isObject()) return ecs::kNullEntity;

        const ecs::EntityId e = scene.deserializeEntity(rootJson, parent, &assets.resolver(), true);
        if (!scene.isValid(e)) return ecs::kNullEntity;

        scene.transform(e).position = worldPos;
        markPrefabSubtree(scene, e, prefabId, true);
        scene.updateTransforms();
        return e;
    }

    ecs::EntityId findPrefabRoot(const Scene& scene, ecs::EntityId e)
    {
        ecs::EntityId cur = e;
        while (scene.isValid(cur))
        {
            if (const auto* pc = scene.registry().tryGet<PrefabComponent>(cur))
            {
                if (pc->isRoot) return cur;
            }
            cur = scene.parentOf(cur);
        }
        return ecs::kNullEntity;
    }

    bool applyPrefabOverrides(Scene& scene, ecs::EntityId instanceRoot, AssetDatabase& assets)
    {
        instanceRoot = findPrefabRoot(scene, instanceRoot);
        if (!scene.isValid(instanceRoot)) return false;
        const auto* pc = scene.registry().tryGet<PrefabComponent>(instanceRoot);
        if (!pc || pc->prefab.id == 0) return false;
        const u64 prefabId = pc->prefab.id;
        PrefabAsset* pf = assets.prefab(prefabId);
        if (!pf) return false;

        pf->json = buildPrefabJson(scene, instanceRoot, assets, pf->name);
        if (!pf->filePath.empty())
        {
            std::ofstream out(pf->filePath, std::ios::binary | std::ios::trunc);
            if (out) out.write(pf->json.data(), static_cast<std::streamsize>(pf->json.size()));
        }

        // Collect all other roots referencing this prefab
        std::vector<ecs::EntityId> others;
        scene.registry().each<PrefabComponent>([&](ecs::EntityId e, const PrefabComponent& other) {
            if (e != instanceRoot && other.isRoot && other.prefab.id == prefabId) others.push_back(e);
        });

        for (ecs::EntityId other : others)
        {
            if (!scene.isValid(other)) continue;
            const std::string savedName = scene.name(other);
            const DVec3 savedPos  = scene.transform(other).position;
            const Quat savedRot   = scene.transform(other).rotation;
            const Vec3 savedScale = scene.transform(other).scale;
            const ecs::EntityId savedParent = scene.parentOf(other);

            scene.destroyEntity(other);
            const ecs::EntityId rebuilt = instantiatePrefab(scene, assets, prefabId, savedPos, savedParent);
            if (scene.isValid(rebuilt))
            {
                scene.name(rebuilt) = savedName;
                auto& tr = scene.transform(rebuilt);
                tr.position = savedPos;
                tr.rotation = savedRot;
                tr.scale    = savedScale;
            }
        }
        scene.updateTransforms();
        ACH_LOG_INFO("Prefab", "Applied overrides to '{}' ({} other instance(s) updated).", pf->name, others.size());
        return true;
    }

    ecs::EntityId revertPrefabInstance(Scene& scene, ecs::EntityId instanceRoot, AssetDatabase& assets)
    {
        instanceRoot = findPrefabRoot(scene, instanceRoot);
        if (!scene.isValid(instanceRoot)) return ecs::kNullEntity;
        const auto* pc = scene.registry().tryGet<PrefabComponent>(instanceRoot);
        if (!pc || pc->prefab.id == 0) return ecs::kNullEntity;

        const u64 prefabId = pc->prefab.id;
        const DVec3 savedPos  = scene.transform(instanceRoot).position;
        const Quat savedRot   = scene.transform(instanceRoot).rotation;
        const ecs::EntityId savedParent = scene.parentOf(instanceRoot);

        scene.destroyEntity(instanceRoot);
        const ecs::EntityId rebuilt = instantiatePrefab(scene, assets, prefabId, savedPos, savedParent);
        if (scene.isValid(rebuilt))
        {
            scene.transform(rebuilt).position = savedPos;
            scene.transform(rebuilt).rotation = savedRot;
            scene.updateTransforms();
        }
        return rebuilt;
    }

    void unpackPrefab(Scene& scene, ecs::EntityId instanceRoot)
    {
        instanceRoot = findPrefabRoot(scene, instanceRoot);
        if (!scene.isValid(instanceRoot)) return;
        removePrefabSubtree(scene, instanceRoot);
    }
}
