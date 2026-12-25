#include <Acheron/World/Levels.h>
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Core/JobSystem.h>
#include <Acheron/Entity/EntityClass.h>
#include <Acheron/World/Navigation.h>
#include <algorithm>
#include <cmath>
#include <format>
#include <map>
#include <unordered_map>

namespace acheron::world
{
    namespace
    {
        // Something of it is at a place: seen, heard or touched there.
        bool hasPlace(const ecs::Registry& r, EntityId e)
        {
            return r.has<MeshRendererComponent>(e) || r.has<SkinnedMeshComponent>(e) || r.has<ColliderComponent>(e) || r.has<RigidBodyComponent>(e) || r.has<LightComponent>(e) ||
                   r.has<AudioSourceComponent>(e) || r.has<ParticleEmitterComponent>(e) || r.has<DecalComponent>(e) || r.has<FogVolumeComponent>(e) || r.has<ForceZoneComponent>(e) ||
                   r.has<NavAreaComponent>(e) || r.has<NavLinkComponent>(e) || r.has<WaterObstacleComponent>(e) || r.has<BlockComponent>(e) || r.has<SplineMeshComponent>(e);
        }

        template <typename F>
        void each(const Scene& scene, EntityId e, F&& f)
        {
            f(e);
            for (const EntityId c : scene.childrenOf(e)) if (scene.isValid(c)) each(scene, c, f);
        }

        bool isSky(const ecs::Registry& r, EntityId e)
        {
            const LightComponent* l = r.tryGet<LightComponent>(e);
            return r.has<EnvironmentComponent>(e) || r.has<CameraComponent>(e) || r.has<WorldCellsComponent>(e) || r.has<OceanComponent>(e) || (l && l->type == LightType::Directional);
        }

        JsonValue numbers(const DVec3& v) { return JsonValue(JsonValue::Array{ JsonValue(v.x), JsonValue(v.y), JsonValue(v.z) }); }
        DVec3 place(const JsonValue& v) { return { v[0].asNumber(), v[1].asNumber(), v[2].asNumber() }; }

        // { "entities", "pictures", "sky", "bounds" }
        JsonValue::Object pieceOf(const Scene& scene, const content::AssetDatabase& assets, std::span<const EntityId> roots, f32 atLeast, bool onlyEntities)
        {
            JsonValue::Object o;
            JsonValue::Array entities, pictures, sky;
            DVec3 low{ 1e30, 1e30, 1e30 }, high{ -1e30, -1e30, -1e30 };
            for (const EntityId e : roots)
            {
                entities.push_back(scene.serializeEntity(e, &assets.resolver()));
                if (onlyEntities) continue;
                if (std::optional<JsonValue> p = pictureOf(scene, assets, e, atLeast)) pictures.push_back(std::move(*p));
                if (isSky(scene.registry(), e)) { sky.emplace_back(reflect::uuidText(scene.uuid(e))); continue; }
                DVec3 a, b;
                if (!boundsOf(scene, assets, e, a, b)) continue;
                low  = { (std::min)(low.x, a.x), (std::min)(low.y, a.y), (std::min)(low.z, a.z) };
                high = { (std::max)(high.x, b.x), (std::max)(high.y, b.y), (std::max)(high.z, b.z) };
            }
            o["entities"] = JsonValue(std::move(entities));
            if (!onlyEntities) o["pictures"] = JsonValue(std::move(pictures));
            if (!sky.empty()) o["sky"] = JsonValue(std::move(sky));
            if (low.x <= high.x) o["bounds"] = JsonValue(JsonValue::Array{ numbers(low), numbers(high) });
            return o;
        }

        const JsonValue& positionOf(const JsonValue& entity) { return entity["components"]["Transform"]["position"]; }
    }

    std::string cellPath(const std::string& level, i32 x, i32 z) { return std::format("{}#{}_{}", level, x, z); }
    i32 cellOf(f64 at, f32 size) noexcept { return static_cast<i32>(std::floor(at / (std::max)(static_cast<f64>(size), 1.0))); }

    bool boundsOf(const Scene& scene, const content::AssetDatabase& assets, EntityId root, DVec3& low, DVec3& high)
    {
        low  = { 1e30, 1e30, 1e30 };
        high = { -1e30, -1e30, -1e30 };
        const ecs::Registry& r = scene.registry();
        each(scene, root, [&](EntityId e) {
            if (!hasPlace(r, e)) return;
            const TransformComponent& t = r.get<TransformComponent>(e);
            AABB box{};
            const MeshRendererComponent* m = r.tryGet<MeshRendererComponent>(e);
            const content::MeshAsset* mesh = m ? assets.mesh(m->mesh.id) : nullptr;
            const Mat4 turn = t.world.withTranslation({ 0, 0, 0 });
            if (const BlockComponent* b = r.tryGet<BlockComponent>(e))  // its mesh may not be made yet
                box = AABB{ { -b->size.x * 0.5f, 0.0f, -b->size.z * 0.5f }, { b->size.x * 0.5f, b->size.y, b->size.z * 0.5f } }.transformed(turn);
            else if (mesh) box = mesh->bounds.transformed(turn);
            else box = AABB{ { -0.5f, -0.5f, -0.5f }, { 0.5f, 0.5f, 0.5f } };
            low  = { (std::min)(low.x, t.worldPosition.x + box.min.x), (std::min)(low.y, t.worldPosition.y + box.min.y), (std::min)(low.z, t.worldPosition.z + box.min.z) };
            high = { (std::max)(high.x, t.worldPosition.x + box.max.x), (std::max)(high.y, t.worldPosition.y + box.max.y), (std::max)(high.z, t.worldPosition.z + box.max.z) };
        });
        return low.x <= high.x;
    }

    bool staysLoaded(const Scene& scene, const content::AssetDatabase& assets, EntityId root, f32 cellSize)
    {
        const ecs::Registry& r = scene.registry();
        if (const auto* t = r.tryGet<WorldPartitionTagComponent>(root); t && t->alwaysLoaded) return true;
        if (isSky(r, root) || r.has<TerrainComponent>(root) || r.has<LargeTerrainComponent>(root) || r.has<RiverComponent>(root) || r.has<LakeComponent>(root) || r.has<RoadComponent>(root) ||
            r.has<BiomeSpeciesComponent>(root) || r.has<BiomeClearingComponent>(root) || r.has<GrassComponent>(root) || r.has<GroundTexturesComponent>(root) || r.has<StreamingSourceComponent>(root) || r.has<AudioListenerComponent>(root)) return true;
        bool stays = false, somewhere = false;
        each(scene, root, [&](EntityId e) {
            const auto* c = r.tryGet<CharacterControllerComponent>(e);
            stays |= (c && c->enablePlayerInput) || r.has<HeroComponent>(e) || r.has<CameraComponent>(e) || r.has<FoliageComponent>(e) || r.has<LevelPartComponent>(e) ||
                     r.has<WorldMapComponent>(e) || r.has<MapMarkComponent>(e);  // T26.15: a map shows what is far away
            somewhere |= hasPlace(r, e);
        });
        if (stays || !somewhere) return true;
        DVec3 a, b;
        return boundsOf(scene, assets, root, a, b) && (std::max)(b.x - a.x, b.z - a.z) > cellSize * 2.0;
    }

    std::optional<JsonValue> pictureOf(const Scene& scene, const content::AssetDatabase& assets, EntityId root, f32 atLeast)
    {
        const ecs::Registry& r = scene.registry();
        bool seen = false;
        each(scene, root, [&](EntityId e) { seen |= (r.has<MeshRendererComponent>(e) || r.has<BlockComponent>(e)) && !r.has<SkinnedMeshComponent>(e); });
        DVec3 low, high;
        if (!seen || !boundsOf(scene, assets, root, low, high)) return std::nullopt;
        const f64 size = (std::max)({ high.x - low.x, high.y - low.y, high.z - low.z });
        if (size < atLeast) return std::nullopt;

        static const std::vector<const reflect::TypeInfo*> kept = [] {
            std::vector<const reflect::TypeInfo*> out;
            for (const char* n : { "MeshRenderer", "Block", "BlockOpening", "Spline", "SplinePoint", "SplineMesh" }) if (const auto* t = reflect::TypeRegistry::instance().find(n)) out.push_back(t);
            return out;
        }();
        auto& reg = const_cast<ecs::Registry&>(r);
        const auto write = [&](auto&& self, EntityId e) -> std::optional<JsonValue> {
            JsonValue::Object o, components;
            const MeshRendererComponent* m = r.tryGet<MeshRendererComponent>(e);
            if (!r.has<SkinnedMeshComponent>(e) && !r.has<ClothComponent>(e) && (!m || m->visible))
                for (const reflect::TypeInfo* t : kept) if (void* c = t->get(reg, e)) components[t->name] = reflect::toJson(*t, c, &assets.resolver());
            JsonValue::Array children;
            for (const EntityId c : scene.childrenOf(e)) if (scene.isValid(c)) if (std::optional<JsonValue> j = self(self, c)) children.push_back(std::move(*j));
            if (components.empty() && children.empty()) return std::nullopt;
            components["Transform"] = reflect::toJson(*reflect::TypeRegistry::instance().find("Transform"), &reg.get<TransformComponent>(e), &assets.resolver());
            o["name"]       = std::string("[far] ") + r.get<NameComponent>(e).name;
            o["components"] = JsonValue(std::move(components));
            if (!children.empty()) o["children"] = JsonValue(std::move(children));
            return JsonValue(std::move(o));
        };
        std::optional<JsonValue> entity = write(write, root);
        if (!entity) return std::nullopt;
        JsonValue::Object out;
        out["of"]     = reflect::uuidText(scene.uuid(root));
        out["size"]   = size;
        out["entity"] = std::move(*entity);
        return JsonValue(std::move(out));
    }

    LevelPieces cutLevel(const Scene& scene, const content::AssetDatabase& assets, CutFor use, JobSystem* jobs)
    {
        LevelPieces out;
        const WorldCellsComponent* cells = nullptr;
        if (use != CutFor::Part) scene.registry().each<WorldCellsComponent>([&](EntityId e, const WorldCellsComponent& c) { if (!cells && !scene.isValid(scene.parentOf(e)) && !scene.registry().has<StreamedComponent>(e)) cells = &c; });
        std::vector<EntityId> stay;
        std::map<std::pair<i32, i32>, std::vector<EntityId>> in;
        for (const EntityId e : scene.roots())
        {
            if (scene.registry().has<StreamedComponent>(e)) continue;
            const DVec3 at = scene.registry().get<TransformComponent>(e).position;
            if (!cells || staysLoaded(scene, assets, e, cells->cellSize)) stay.push_back(e);
            else in[{ cellOf(at.x, cells->cellSize), cellOf(at.z, cells->cellSize) }].push_back(e);
        }
        std::vector<std::span<const EntityId>> lists{ stay };
        // What falls comes after what it falls on.
        for (auto& [at, list] : in) std::stable_partition(list.begin(), list.end(), [&](EntityId e) { const ecs::Registry& r = scene.registry(); return !r.has<RigidBodyComponent>(e) && !r.has<CharacterControllerComponent>(e) && !r.has<entity::ClassInstanceComponent>(e); });
        for (const auto& [at, list] : in) { lists.push_back(list); out.cells.push_back({ at.first, at.second, nullptr }); }
        std::vector<JsonValue::Object> pieces(lists.size());
        const f32 atLeast = cells ? cells->farSize : 3.0f;
        const auto some = [&](usize begin, usize end) { for (usize i = begin; i < end; ++i) pieces[i] = pieceOf(scene, assets, lists[i], atLeast, use == CutFor::Play && i == 0); };
        if (jobs) jobs->parallelFor(lists.size(), 1, some);
        else some(0, lists.size());

        out.document = std::move(pieces[0]);
        out.document["format"]  = "AcheronScene";
        out.document["version"] = 1;
        JsonValue::Array list;
        for (usize i = 0; i < out.cells.size(); ++i)
        {
            out.cells[i].piece = std::make_shared<const JsonValue>(std::move(pieces[i + 1]));
            list.emplace_back(JsonValue::Array{ JsonValue(out.cells[i].x), JsonValue(out.cells[i].z) });
        }
        if (cells) out.document["cells"] = JsonValue(std::move(list));
        return out;
    }

    u64 uuidInPart(u64 uuid, u64 part) noexcept
    {
        u64 h = (uuid ^ (part * 0x9E3779B97F4A7C15ull)) + 0xD1B54A32D192ED03ull;
        h = (h ^ (h >> 30)) * 0xBF58476D1CE4E5B9ull;
        h = (h ^ (h >> 27)) * 0x94D049BB133111EBull;
        h ^= h >> 31;
        return h ? h : 1;
    }

    JsonValue placedLevel(const JsonValue& document, const PartPlace& where)
    {
        std::vector<std::string> sky;
        if (where.skipSky) for (const JsonValue& s : document["sky"].asArray()) sky.push_back(s.asString());
        std::unordered_map<std::string, std::string> renamed;
        const auto gather = [&](auto&& self, const JsonValue& v) -> void {
            if (v.isArray()) for (const JsonValue& x : v.asArray()) self(self, x);
            for (const auto& [k, x] : v.asObject())
            {
                if (k == "uuid" && x.isString()) renamed.emplace(x.asString(), reflect::uuidText(uuidInPart(reflect::uuidOf(x.asString()), where.part)));
                else self(self, x);
            }
        };
        gather(gather, document["entities"]);
        // References are uuids too, wherever they stand.
        const auto rename = [&](auto&& self, const JsonValue& v) -> JsonValue {
            if (v.isString()) { const auto it = renamed.find(v.asString()); return it != renamed.end() ? JsonValue(it->second) : v; }
            if (v.isArray()) { JsonValue::Array a; a.reserve(v.size()); for (const JsonValue& x : v.asArray()) a.push_back(self(self, x)); return JsonValue(std::move(a)); }
            if (!v.isObject()) return v;
            JsonValue::Object o;
            for (const auto& [k, x] : v.asObject()) o[k] = self(self, x);
            return JsonValue(std::move(o));
        };
        const auto moved = [&](const DVec3& p) { return where.position + DVec3(where.rotation.rotate(Vec3(static_cast<f32>(p.x), static_cast<f32>(p.y), static_cast<f32>(p.z)) * where.scale)); };
        const auto put = [&](const JsonValue& entity) {
            JsonValue::Object o = entity.asObject(), components = entity["components"].asObject(), t = components["Transform"].asObject();
            const JsonValue& r = entity["components"]["Transform"]["rotation"];
            const Quat own = r.isArray() ? Quat{ r[0].asFloat(), r[1].asFloat(), r[2].asFloat(), r[3].asFloat() } : Quat::identity();
            const Quat q = (where.rotation * own).normalized();
            t["position"] = numbers(moved(place(positionOf(entity))));
            t["rotation"] = JsonValue(JsonValue::Array{ JsonValue(q.x), JsonValue(q.y), JsonValue(q.z), JsonValue(q.w) });
            if (where.scale != 1.0f)
            {
                const JsonValue& s = entity["components"]["Transform"]["scale"];
                const DVec3 one = s.isArray() ? place(s) : DVec3{ 1, 1, 1 };
                t["scale"] = numbers({ one.x * where.scale, one.y * where.scale, one.z * where.scale });
            }
            components["Transform"] = JsonValue(std::move(t));
            o["components"] = JsonValue(std::move(components));
            return JsonValue(std::move(o));
        };

        JsonValue::Object out;
        JsonValue::Array entities, pictures;
        for (const JsonValue& e : document["entities"].asArray())
            if (std::find(sky.begin(), sky.end(), e["uuid"].asString()) == sky.end()) entities.push_back(rename(rename, put(e)));
        for (const JsonValue& p : document["pictures"].asArray())
        {
            JsonValue::Object o = p.asObject();
            o["size"]   = p["size"].asNumber() * where.scale;
            o["entity"] = put(p["entity"]);
            pictures.push_back(rename(rename, JsonValue(std::move(o))));
        }
        std::stable_partition(entities.begin(), entities.end(), [](const JsonValue& e) { return !(e["class"].isString() || e["components"].contains("RigidBody") || e["components"].contains("CharacterController")); });
        out["entities"] = JsonValue(std::move(entities));
        out["pictures"] = JsonValue(std::move(pictures));
        if (const JsonValue& b = document["bounds"]; b.isArray())
        {
            const DVec3 a = place(b[0]), c = place(b[1]);
            DVec3 low{ 1e30, 1e30, 1e30 }, high{ -1e30, -1e30, -1e30 };
            for (u32 i = 0; i < 8; ++i)
            {
                const DVec3 p = moved({ i & 1 ? c.x : a.x, i & 2 ? c.y : a.y, i & 4 ? c.z : a.z });
                low  = { (std::min)(low.x, p.x), (std::min)(low.y, p.y), (std::min)(low.z, p.z) };
                high = { (std::max)(high.x, p.x), (std::max)(high.y, p.y), (std::max)(high.z, p.z) };
            }
            out["bounds"] = JsonValue(JsonValue::Array{ numbers(low), numbers(high) });
        }
        return JsonValue(std::move(out));
    }

    std::vector<std::string> levelsInside(const Scene& scene)
    {
        std::vector<std::string> out;
        scene.registry().each<LevelPartComponent>([&](EntityId, const LevelPartComponent& p) {
            if (!p.level.empty() && std::find(out.begin(), out.end(), p.level) == out.end()) out.push_back(p.level);
        });
        return out;
    }
}
