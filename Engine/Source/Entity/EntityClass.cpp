#include <Acheron/Entity/EntityClass.h>
#include <Acheron/World/Levels.h>
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Content/Garment.h>
#include <Acheron/Core/JsonWriter.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Entity/EntityRuntime.h>
#include <Acheron/Script/ScriptLogic.h>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace acheron::entity
{
    using reflect::AssetKind;
    using reflect::DynamicObject;
    using reflect::EntityRef;
    using reflect::FieldInfo;
    using reflect::FieldType;
    using reflect::TypeInfo;
    using reflect::TypeRegistry;
    using world::Scene;

    namespace
    {
        const u8* at(const void* object, const FieldInfo& f) { return static_cast<const u8*>(object) + f.offset; }
        u8* at(void* object, const FieldInfo& f) { return static_cast<u8*>(object) + f.offset; }

        std::string hex(u64 v)
        {
            char buf[24];
            std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(v));
            return buf;
        }

        std::string join(const std::string& path, const std::string& id) { return path.empty() ? id : path + "/" + id; }

        const TypeInfo& makeSettingsType()
        {
            static const TypeInfo& type = reflect::TypeBuilder<ClassSettings>("ClassSettings", "Class")
                .field("logic", &ClassSettings::logic, "Logic")
                .field("updateNear", &ClassSettings::updateNear, "Full Rate (m)").range(0.0f, 5000.0f).speed(0.5f)
                .field("updateSleep", &ClassSettings::updateSleep, "Sleep From (m)").range(0.0f, 20000.0f).speed(1.0f)
                .field("updateInterval", &ClassSettings::updateInterval, "Interval (s)").range(0.0f, 60.0f).speed(0.01f)
                .field("network", &ClassSettings::network, "Network").enumNames({ "Shared", "Shared, Logic Everywhere", "Every Computer Its Own" })
                .field("networkRange", &ClassSettings::networkRange, "Sent Within (m)").range(0.0f, 20000.0f).speed(1.0f)
                .field("networkRate", &ClassSettings::networkRate, "Times per Second").range(1.0f, 60.0f).speed(0.1f)
                .field("networkMessages", &ClassSettings::networkMessages, "Messages From Others")
                .type();
            return type;
        }

        // A value of a class as it is in an instance: references inside of the class point to the instance's entities.
        bool equalInInstance(const FieldInfo& f, const void* ofClass, const void* ofInstance, const ClassLibrary::UuidMap& refs)
        {
            if (f.type != FieldType::Entity) return reflect::equalValue(f, ofClass, ofInstance);
            const auto same = [&](const EntityRef& c, const EntityRef& i) {
                const auto it = refs.find(c.uuid);
                return (it == refs.end() ? c.uuid : it->second) == i.uuid;
            };
            if (!f.isArray) return same(*static_cast<const EntityRef*>(ofClass), *static_cast<const EntityRef*>(ofInstance));
            const auto& c = *static_cast<const std::vector<EntityRef>*>(ofClass);
            const auto& i = *static_cast<const std::vector<EntityRef>*>(ofInstance);
            return std::equal(c.begin(), c.end(), i.begin(), i.end(), same);
        }

        void remapObject(const TypeInfo& type, void* object, const ClassLibrary::UuidMap& map)
        {
            reflect::eachEntityRef(type, object, [&](EntityRef& r) {
                if (const auto it = map.find(r.uuid); it != map.end()) r.uuid = it->second;
            });
        }

        void copyInstanceValue(const FieldInfo& f, void* to, const void* ofClass, const ClassLibrary::UuidMap& refs)
        {
            reflect::copyValue(f, to, ofClass);
            if (f.type != FieldType::Entity) return;
            const auto map = [&](EntityRef& r) { if (const auto it = refs.find(r.uuid); it != refs.end()) r.uuid = it->second; };
            if (!f.isArray) map(*static_cast<EntityRef*>(to));
            else for (EntityRef& r : *static_cast<std::vector<EntityRef>*>(to)) map(r);
        }

        bool hasRefs(const TypeInfo& type)
        {
            return std::any_of(type.fields.begin(), type.fields.end(), [](const FieldInfo& f) { return f.type == FieldType::Entity; });
        }

        void collectRefs(const ClassNode& node, const std::string& path, u64 from, u64 to, const std::string& toPrefix, ClassLibrary::UuidMap& out)
        {
            out[nodeUuid(from, path)] = nodeUuid(to, path.empty() ? toPrefix : join(toPrefix, path));
            for (const ClassNode& c : node.children) collectRefs(c, join(path, c.id), from, to, toPrefix, out);
        }

        // References in the templates below `node`; templates are shared, so a changed one is copied first.
        void remapNode(ClassNode& node, const ClassLibrary::UuidMap& map)
        {
            for (ComponentTemplate& c : node.components)
            {
                if (!hasRefs(*c.type)) continue;
                std::shared_ptr<void> copy = c.type->make();
                c.type->assign(copy.get(), c.object.get());
                remapObject(*c.type, copy.get(), map);
                c.object = std::move(copy);
            }
            if (node.values.type()) remapObject(*node.values.type(), node.values.data(), map);
            for (ClassNode& c : node.children) remapNode(c, map);
        }

        // A component without the fields that have the value every new one has.
        JsonValue::Object ownFields(const TypeInfo& type, const void* object, const reflect::AssetResolver& assets)
        {
            const std::shared_ptr<void> fresh = type.make();
            JsonValue::Object out;
            for (const FieldInfo& f : type.fields)
                if (!reflect::equalValue(f, at(fresh.get(), f), at(object, f))) out[f.name] = reflect::valueToJson(f, at(object, f), &assets);
            return out;
        }

        JsonValue ownComponents(const JsonValue& components, const reflect::AssetResolver& assets)
        {
            JsonValue::Object out;
            for (const auto& [typeName, data] : components.asObject())
            {
                const TypeInfo* type = TypeRegistry::instance().find(typeName);
                if (!type) continue;
                const std::shared_ptr<void> object = type->make();
                reflect::fromJson(*type, object.get(), data, &assets);
                JsonValue::Object own = ownFields(*type, object.get(), assets);
                if (!own.empty() || typeName != "Transform") out[typeName] = JsonValue(std::move(own));
            }
            return JsonValue(std::move(out));
        }

        void adoptExtras(JsonValue::Object& node, const std::string& path, ClassLibrary::UuidMap& uuids, content::AssetDatabase& assets);

        // Extra entities of an instance, written the way a class describes its children.
        JsonValue asNode(const JsonValue& entity, std::vector<std::string>& taken, const std::string& path, ClassLibrary::UuidMap& uuids,
                         content::AssetDatabase& assets)
        {
            JsonValue::Object o = entity.asObject();
            std::string id = o["id"].isString() ? o["id"].asString() : o["name"].asString();
            if (id.empty()) id = "Entity";
            std::replace(id.begin(), id.end(), '/', '_');
            const std::string base = id;
            for (u32 n = 2; std::find(taken.begin(), taken.end(), id) != taken.end(); ++n) id = std::format("{} {}", base, n);
            taken.push_back(id);
            const std::string here = join(path, id);
            const u64 uuid = std::strtoull(o["uuid"].asString().c_str(), nullptr, 16);
            uuids[uuid] = nodeUuid(kTemplateRoot, here);
            if (o.contains("class"))
            {
                const auto cls = assets.classLibrary().find(assets.resolve(o["class"].asString(), AssetKind::Class));
                if (cls) collectRefs(cls->root, "", uuid, kTemplateRoot, here, uuids);
            }
            else
            {
                o["extra"] = o["children"];
                o.erase("children");
                o["components"] = ownComponents(o["components"], assets.resolver());
            }
            adoptExtras(o, here, uuids, assets);
            o["id"] = id;
            if (o["name"].asString() == id) o.erase("name");
            o.erase("uuid");
            return JsonValue(std::move(o));
        }

        void replaceUuids(JsonValue& v, const std::unordered_map<std::string, std::string>& map)
        {
            if (v.isString())
            {
                if (const auto it = map.find(v.asString()); it != map.end()) v = JsonValue(it->second);
            }
            else if (v.isArray())
            {
                JsonValue::Array a = v.asArray();
                for (JsonValue& e : a) replaceUuids(e, map);
                v = JsonValue(std::move(a));
            }
            else if (v.isObject())
            {
                JsonValue::Object o = v.asObject();
                for (auto& [k, e] : o) replaceUuids(e, map);
                v = JsonValue(std::move(o));
            }
        }

        // Paths of all nodes: "node:Panel/Handle" reads better in a file than a number.
        using PathMap = std::unordered_map<std::string, std::string>;
        void collectPaths(const ClassNode& node, const std::string& path, PathMap& out)
        {
            out[hex(nodeUuid(kTemplateRoot, path))] = "node:" + path;
            for (const ClassNode& c : node.children) collectPaths(c, join(path, c.id), out);
        }
        void collectPaths(const JsonValue& node, const std::string& path, content::AssetDatabase& assets, PathMap& out)
        {
            out[hex(nodeUuid(kTemplateRoot, path))] = "node:" + path;
            if (node["class"].isString())
                if (const auto cls = assets.classLibrary().find(assets.resolve(node["class"].asString(), AssetKind::Class))) collectPaths(cls->root, path, out);
            for (const JsonValue& c : node["children"].asArray()) collectPaths(c, join(path, c["id"].asString()), assets, out);
        }

        // The extras of all nodes become children.
        void adoptExtras(JsonValue::Object& node, const std::string& path, ClassLibrary::UuidMap& uuids, content::AssetDatabase& assets)
        {
            JsonValue::Array children;
            std::vector<std::string> ids;
            for (const JsonValue& c : node["children"].asArray())
            {
                JsonValue::Object o = c.asObject();
                ids.push_back(o["id"].asString());
                adoptExtras(o, join(path, ids.back()), uuids, assets);
                children.push_back(JsonValue(std::move(o)));
            }
            for (const JsonValue& c : node["removedChildren"].asArray()) ids.push_back(c.asString());  // not to be used again
            for (const JsonValue& c : node["extra"].asArray()) children.push_back(asNode(c, ids, path, uuids, assets));
            node.erase("extra");
            node.erase("children");
            if (!children.empty()) node["children"] = JsonValue(std::move(children));
        }

        bool readProperty(const JsonValue& j, const reflect::AssetResolver& assets, FieldInfo& f, std::string& error)
        {
            static constexpr std::pair<const char*, FieldType> kTypes[] = {
                { "Bool", FieldType::Bool },         { "Int", FieldType::Int },       { "Float", FieldType::Float }, { "Vec3", FieldType::Vec3 },
                { "Color", FieldType::Color },       { "Rotation", FieldType::Rotation }, { "String", FieldType::String }, { "Asset", FieldType::Asset },
                { "Enum", FieldType::Enum },         { "Position", FieldType::DVec3 }, { "Entity", FieldType::Entity } };
            static constexpr std::pair<const char*, AssetKind> kKinds[] = {
                { "Mesh", AssetKind::Mesh },     { "Material", AssetKind::Material }, { "Texture", AssetKind::Texture }, { "Skeleton", AssetKind::Skeleton },
                { "AnimClip", AssetKind::AnimClip }, { "Audio", AssetKind::Audio },   { "Script", AssetKind::Script },   { "Prefab", AssetKind::Prefab },
                { "Class", AssetKind::Class }, { "AnimGraph", AssetKind::AnimGraph }, { "Effect", AssetKind::Effect }, { "Sound", AssetKind::Sound }, { "Sprite", AssetKind::Sprite }, { "Weather", AssetKind::Weather } };
            (void)assets;
            f.name = j["name"].asString();
            if (f.name.empty()) { error = "a property has no name"; return false; }
            const auto type = std::find_if(std::begin(kTypes), std::end(kTypes), [&](const auto& t) { return j["type"].asString() == t.first; });
            if (type == std::end(kTypes)) { error = std::format("property '{}' has the unknown type '{}'", f.name, j["type"].asString()); return false; }
            f.type    = type->second;
            f.label   = j["label"].isString() ? j["label"].asString() : f.name;
            f.tooltip = j["tooltip"].asString();
            f.min     = j["min"].asFloat();
            f.max     = j["max"].asFloat();
            f.speed   = j["speed"].asFloat(f.max > f.min ? (f.max - f.min) / 500.0f : 0.1f);
            f.isArray = j["array"].asBool();
            for (const JsonValue& e : j["enum"].asArray()) f.enumNames.push_back(e.asString());
            for (const auto& [name, kind] : kKinds) if (j["asset"].asString() == name) f.assetKind = kind;
            return true;
        }
    }

    const TypeInfo& classSettingsType() { return makeSettingsType(); }

    u64 nodeUuid(u64 root, std::string_view path) noexcept
    {
        while (!path.empty())
        {
            const usize end = (std::min)(path.find('/'), path.size());
            u64 h = root ^ 0x9E3779B97F4A7C15ull;
            for (const char c : path.substr(0, end))
            {
                h ^= static_cast<u8>(c);
                h *= 0x100000001B3ull;
                h ^= h >> 29;
            }
            h = (h ^ (h >> 30)) * 0xBF58476D1CE4E5B9ull;
            h = (h ^ (h >> 27)) * 0x94D049BB133111EBull;
            h ^= h >> 31;
            root = h ? h : 1;
            path.remove_prefix((std::min)(end + 1, path.size()));
        }
        return root;
    }

    const ComponentTemplate* ClassNode::component(const TypeInfo* type) const noexcept
    {
        for (const ComponentTemplate& c : components) if (c.type == type) return &c;
        return nullptr;
    }

    const ClassNode* ClassNode::child(std::string_view childId) const noexcept
    {
        for (const ClassNode& c : children) if (c.id == childId) return &c;
        return nullptr;
    }

    bool EntityClass::isA(u64 classId) const noexcept
    {
        for (const EntityClass* c = this; c; c = c->parent.get()) if (c->id == classId) return true;
        return false;
    }

    // ---- resolving --------------------------------------------------------------------------------------------------
    std::shared_ptr<const EntityClass> ClassLibrary::find(u64 classId)
    {
        std::vector<u64> stack;
        return resolve(classId, stack);
    }

    std::shared_ptr<const EntityClass> ClassLibrary::resolve(u64 classId, std::vector<u64>& stack)
    {
        if (const auto it = m_classes.find(classId); it != m_classes.end()) return it->second;
        const content::ClassAsset* asset = m_assets.entityClass(classId);
        if (!asset) return nullptr;  // may be added later
        if (std::find(stack.begin(), stack.end(), classId) != stack.end())
        {
            ACH_LOG_WARN("Classes", "'{}' contains or inherits from itself.", asset->path);
            return nullptr;
        }
        stack.push_back(classId);
        const auto finish = [&](std::shared_ptr<const EntityClass> result) {
            stack.pop_back();
            m_classes[classId] = result;
            return result;
        };
        const auto parsed = JsonValue::parse(asset->json);
        if (!parsed)
        {
            ACH_LOG_WARN("Classes", "'{}': {}", asset->path, parsed.error());
            return finish(nullptr);
        }
        const JsonValue& doc = *parsed;
        const reflect::AssetResolver& assets = m_assets.resolver();

        auto cls = std::make_shared<EntityClass>();
        cls->id         = classId;
        cls->name       = asset->name;
        cls->path       = asset->path;
        if (const auto parts = m_draftParts.find(classId); parts != m_draftParts.end()) cls->draftParts = parts->second;
        cls->isAbstract = doc["abstract"].asBool();
        if (doc["parent"].isString() && !doc["parent"].asString().empty())
        {
            cls->parent = resolve(m_assets.resolve(doc["parent"].asString(), AssetKind::Class), stack);
            if (!cls->parent)
            {
                ACH_LOG_WARN("Classes", "'{}': its parent '{}' cannot be used.", asset->path, doc["parent"].asString());
                return finish(nullptr);
            }
            cls->settings = cls->parent->settings;
            cls->root     = cls->parent->root;
            cls->madeOf   = cls->parent->madeOf;
            cls->logic    = cls->parent->logic;
        }
        else
        {
            const TypeInfo* transform = TypeRegistry::instance().find("Transform");
            cls->root.components.push_back({ transform, transform->make() });
        }
        cls->root.name = cls->name;
        cls->madeOf.push_back(classId);
        reflect::fromJson(classSettingsType(), &cls->settings, doc["settings"], &assets);

        // Properties come from the class file and from its logic: a script declares them, C++ logic has them as visible fields.
        JsonValue::Array described = doc["properties"].asArray();
        std::shared_ptr<const LogicInfo> logic;
        if (const std::string& name = doc["settings"]["logic"].asString(); !name.empty() && std::find(cls->logic.begin(), cls->logic.end(), name) == cls->logic.end())
        {
            cls->logic.push_back(name);
            if (!script::isScriptPath(name)) logic = LogicRegistry::instance().find(name);
            else if (const content::ScriptAsset* s = m_assets.script(m_assets.resolve(name, AssetKind::Script)))
            {
                JsonValue::Array declared;
                std::string error;
                if (!script::scriptProperties(s->source, declared, error)) ACH_LOG_WARN("Script", "{}: {}", name, error);
                for (JsonValue& p : declared) described.push_back(std::move(p));
            }
        }
        cls->settings.logic = cls->logic.empty() ? std::string() : cls->logic.back();

        std::vector<FieldInfo> own;
        std::vector<std::pair<std::string, const JsonValue*>> defaults;
        const TypeInfo* inherited = cls->parent ? cls->parent->properties.get() : nullptr;
        for (const JsonValue& p : described)
        {
            FieldInfo f;
            std::string error;
            if (!readProperty(p, assets, f, error)) { ACH_LOG_WARN("Classes", "'{}': {}.", asset->path, error); continue; }
            const bool twice = std::any_of(own.begin(), own.end(), [&](const FieldInfo& o) { return o.name == f.name; });
            if (twice || (inherited && inherited->field(f.name)))
            {
                ACH_LOG_WARN("Classes", "'{}': the property '{}' exists already; give it a value in \"values\" instead.", asset->path, f.name);
                continue;
            }
            defaults.emplace_back(f.name, &p["default"]);
            own.push_back(std::move(f));
        }
        if (logic) for (const FieldInfo& f : logic->type.fields)
        {
            const bool twice = std::any_of(own.begin(), own.end(), [&](const FieldInfo& o) { return o.name == f.name; });
            if (!f.hidden && !twice && !(inherited && inherited->field(f.name))) own.push_back(f);
        }
        cls->properties = reflect::makeDynamicType(cls->name, inherited, std::move(own));
        DynamicObject values(cls->properties);
        if (cls->parent)
        {
            for (const FieldInfo& f : inherited->fields) reflect::copyValue(f, at(values.data(), f), at(cls->root.values.data(), f));
        }
        if (logic && logic->object)
        {
            const std::unique_ptr<EntityLogic> fresh = logic->make();
            for (const FieldInfo& f : logic->type.fields)
            {
                const FieldInfo* to = f.hidden || (inherited && inherited->field(f.name)) ? nullptr : cls->properties->field(f.name);
                if (to && to->type == f.type && to->isArray == f.isArray) reflect::copyValue(f, at(values.data(), *to), at(logic->object(*fresh), f));
            }
        }
        for (const auto& [name, value] : defaults)
        {
            const FieldInfo& f = *cls->properties->field(name);
            if (!value->isNull()) reflect::valueFromJson(f, at(values.data(), f), *value, &assets);
        }
        cls->root.values = std::move(values);

        applyDifference(cls->root, doc, "", false, stack, &cls->madeOf);
        std::sort(cls->madeOf.begin(), cls->madeOf.end());
        cls->madeOf.erase(std::unique(cls->madeOf.begin(), cls->madeOf.end()), cls->madeOf.end());
        return finish(std::move(cls));
    }

    void ClassLibrary::applyDifference(ClassNode& node, const JsonValue& json, const std::string& path, bool instance, std::vector<u64>& stack,
                                       std::vector<u64>* madeOf)
    {
        const reflect::AssetResolver& assets = m_assets.resolver();
        if (!path.empty() && json["name"].isString()) node.name = json["name"].asString();
        if (node.values.type()) reflect::fromJson(*node.values.type(), node.values.data(), json["values"], &assets);
        for (const JsonValue& r : json["removed"].asArray())
            std::erase_if(node.components, [&](const ComponentTemplate& c) { return c.type->name == r.asString() && c.type->name != "Transform"; });
        for (const auto& [typeName, data] : json["components"].asObject())
        {
            const TypeInfo* type = TypeRegistry::instance().find(typeName);
            if (!type || !type->isComponent)
            {
                ACH_LOG_WARN("Classes", "Unknown component '{}' skipped.", typeName);
                continue;
            }
            const auto it = std::find_if(node.components.begin(), node.components.end(), [&](const ComponentTemplate& c) { return c.type == type; });
            std::shared_ptr<void> object = type->make();
            if (it != node.components.end()) type->assign(object.get(), it->object.get());
            reflect::fromJson(*type, object.get(), data, &assets);
            if (it != node.components.end()) it->object = std::move(object);
            else node.components.push_back({ type, std::move(object) });
        }
        for (const JsonValue& r : json["removedChildren"].asArray())
            std::erase_if(node.children, [&](const ClassNode& c) { return c.id == r.asString(); });
        for (const JsonValue& c : json["children"].asArray())
        {
            const std::string& id = c["id"].asString();
            if (id.empty() || id.find('/') != std::string::npos)
            {
                ACH_LOG_WARN("Classes", "A child without an id, or with '/' in it, is skipped ('{}').", id);
                continue;
            }
            const std::string childPath = join(path, id);
            auto it = std::find_if(node.children.begin(), node.children.end(), [&](const ClassNode& n) { return n.id == id; });
            if (it == node.children.end())
            {
                if (instance) continue;  // the class has no such child any more
                ClassNode added;
                if (c["class"].isString())
                {
                    const auto cls = resolve(m_assets.resolve(c["class"].asString(), AssetKind::Class), stack);
                    if (!cls) { ACH_LOG_WARN("Classes", "Child '{}': its class '{}' cannot be used.", id, c["class"].asString()); continue; }
                    added     = cls->root;
                    added.cls = cls;
                    UuidMap moved;
                    collectRefs(added, "", kTemplateRoot, kTemplateRoot, childPath, moved);
                    remapNode(added, moved);
                    if (madeOf) madeOf->insert(madeOf->end(), cls->madeOf.begin(), cls->madeOf.end());
                }
                else
                {
                    const TypeInfo* transform = TypeRegistry::instance().find("Transform");
                    added.components.push_back({ transform, transform->make() });
                }
                added.id   = id;
                added.name = id;
                node.children.push_back(std::move(added));
                it = node.children.end() - 1;
            }
            applyDifference(*it, c, childPath, instance, stack, madeOf);
        }
    }

    // ---- instances --------------------------------------------------------------------------------------------------
    EntityId ClassLibrary::spawnNode(Scene& scene, const ClassNode& node, const std::shared_ptr<const EntityClass>& cls, EntityId parent, u64 rootUuid,
                                     const std::string& path, const UuidMap& refs)
    {
        const EntityId e = scene.createEntity(node.name, parent, nodeUuid(rootUuid, path));
        ecs::Registry& reg = scene.registry();
        for (const ComponentTemplate& c : node.components)
        {
            void* object = c.type->get(reg, e);
            if (!object) object = c.type->add(reg, e);
            c.type->assign(object, c.object.get());
            if (hasRefs(*c.type)) remapObject(*c.type, object, refs);
        }
        ClassInstanceComponent instance;
        instance.node = node.id;
        if (cls)
        {
            instance.cls.id   = cls->id;
            instance.resolved = cls;
            instance.values   = node.values;
            if (instance.values.type()) remapObject(*instance.values.type(), instance.values.data(), refs);
        }
        reg.emplace<ClassInstanceComponent>(e, std::move(instance));
        for (const ClassNode& c : node.children) (void)spawnNode(scene, c, c.cls, e, rootUuid, join(path, c.id), refs);
        return e;
    }

    EntityId ClassLibrary::spawn(Scene& scene, u64 classId, const DVec3& position, const Quat& rotation, EntityId parent, u64 uuid)
    {
        const auto cls = find(classId);
        if (!cls || cls->isAbstract)
        {
            ACH_LOG_WARN("Classes", "Cannot make an instance of '{}'{}.", m_assets.nameOf(classId), cls ? ": it is abstract" : "");
            return ecs::kNullEntity;
        }
        if (!uuid) uuid = Scene::newUuid();
        UuidMap refs;
        collectRefs(cls->root, "", kTemplateRoot, uuid, "", refs);
        const EntityId e = spawnNode(scene, cls->root, cls, parent, uuid, "", refs);
        world::TransformComponent& t = scene.transform(e);
        t.position = position;
        t.rotation = (t.rotation * rotation).normalized();
        content::syncSceneGarments(scene, m_assets, e);  // T23.2
        return e;
    }

    EntityId ClassLibrary::load(Scene& scene, const JsonValue& json, EntityId parent, bool freshUuids, UuidMap* renamed)
    {
        const u64 saved = std::strtoull(json["uuid"].asString().c_str(), nullptr, 16);
        const u64 uuid  = freshUuids || saved == 0 ? Scene::newUuid() : saved;
        const std::string& path = json["class"].asString();
        const auto cls = find(m_assets.resolve(path, AssetKind::Class));
        if (!cls)
        {
            // The class file may come back: keep the text, show an empty entity in its place.
            ACH_LOG_WARN("Classes", "'{}': its class '{}' cannot be used; the entity is kept as it was saved.", json["name"].asString(), path);
            const EntityId e = scene.createEntity(json["name"].asString(), parent, uuid);
            const TypeInfo* transform = TypeRegistry::instance().find("Transform");
            reflect::fromJson(*transform, transform->get(scene.registry(), e), json["components"]["Transform"], &m_assets.resolver());
            ClassInstanceComponent instance;
            instance.missing = json;
            scene.registry().emplace<ClassInstanceComponent>(e, std::move(instance));
            if (renamed) (*renamed)[saved] = uuid;
            return e;
        }
        ClassNode node = cls->root;
        std::vector<u64> stack;
        applyDifference(node, json, "", true, stack, nullptr);
        if (json["name"].isString()) node.name = json["name"].asString();
        node.id = json["id"].asString();
        UuidMap refs;
        collectRefs(cls->root, "", kTemplateRoot, uuid, "", refs);  // all of the class: also what this instance removed
        if (renamed) collectRefs(cls->root, "", saved, uuid, "", *renamed);
        const EntityId e = spawnNode(scene, node, cls, parent, uuid, "", refs);
        loadExtra(scene, json, e, freshUuids);
        content::syncSceneGarments(scene, m_assets, e);  // T23.2
        return e;
    }

    void ClassLibrary::loadExtra(Scene& scene, const JsonValue& json, EntityId e, bool freshUuids)
    {
        for (const JsonValue& c : json["children"].asArray())
        {
            const std::vector<EntityId> children = scene.childrenOf(e);
            for (const EntityId child : children)
            {
                const auto* i = scene.registry().tryGet<ClassInstanceComponent>(child);
                if (i && i->node == c["id"].asString()) loadExtra(scene, c, child, freshUuids);
            }
        }
        for (const JsonValue& x : json["extra"].asArray()) (void)scene.deserializeEntity(x, e, &m_assets.resolver(), freshUuids);
    }

    JsonValue ClassLibrary::save(const Scene& scene, EntityId root) const
    {
        const auto& instance = *scene.registry().tryGet<ClassInstanceComponent>(root);
        if (!instance.resolved) return instance.missing;
        UuidMap refs;
        collectRefs(instance.resolved->root, "", kTemplateRoot, scene.uuid(root), "", refs);
        JsonValue::Object out;
        difference(out, scene, root, instance.resolved->root, refs);
        out["uuid"]  = hex(scene.uuid(root));
        out["name"]  = scene.registry().get<world::NameComponent>(root).name;
        out["class"] = instance.resolved->path;
        if (!instance.node.empty()) out["id"] = instance.node;
        return JsonValue(std::move(out));
    }

    void ClassLibrary::difference(JsonValue::Object& out, const Scene& scene, EntityId e, const ClassNode& node, const UuidMap& refs) const
    {
        auto& reg = const_cast<ecs::Registry&>(scene.registry());
        const reflect::AssetResolver& assets = m_assets.resolver();
        JsonValue::Object components;
        JsonValue::Array removed;
        for (const auto& type : TypeRegistry::instance().types())
        {
            if (!type->isComponent) continue;
            const void* object = type->get(reg, e);
            const ComponentTemplate* ofClass = node.component(type.get());
            if (!object && ofClass) removed.push_back(JsonValue(type->name));
            if (!object) continue;
            if (!ofClass) { components[type->name] = JsonValue(ownFields(*type, object, assets)); continue; }
            JsonValue::Object changed;
            for (const FieldInfo& f : type->fields)
            {
                if (!equalInInstance(f, at(ofClass->object.get(), f), at(object, f), refs)) changed[f.name] = reflect::valueToJson(f, at(object, f), &assets);
            }
            if (!changed.empty()) components[type->name] = JsonValue(std::move(changed));
        }
        if (!components.empty()) out["components"] = JsonValue(std::move(components));
        if (!removed.empty()) out["removed"] = JsonValue(std::move(removed));

        const auto* self = reg.tryGet<ClassInstanceComponent>(e);
        if (self && self->values.type() && node.values.type())
        {
            JsonValue::Object values;
            for (const FieldInfo& f : self->values.type()->fields)
            {
                if (!equalInInstance(f, at(node.values.data(), f), at(self->values.data(), f), refs))
                    values[f.name] = reflect::valueToJson(f, at(self->values.data(), f), &assets);
            }
            if (!values.empty()) out["values"] = JsonValue(std::move(values));
        }

        JsonValue::Array children, extra, removedChildren;
        std::vector<const ClassNode*> found;
        for (const EntityId c : scene.childrenOf(e))
        {
            if (!scene.isValid(c) || reg.has<world::StreamedComponent>(c) || reg.has<world::PieceComponent>(c)) continue;
            const auto* i = reg.tryGet<ClassInstanceComponent>(c);
            const ClassNode* ofClass = i && !i->node.empty() ? node.child(i->node) : nullptr;
            if (!ofClass || std::find(found.begin(), found.end(), ofClass) != found.end())
            {
                extra.push_back(scene.serializeEntity(c, &assets));
                continue;
            }
            found.push_back(ofClass);
            JsonValue::Object o;
            difference(o, scene, c, *ofClass, refs);
            const std::string& name = reg.get<world::NameComponent>(c).name;
            if (name != ofClass->name) o["name"] = name;
            if (o.empty()) continue;
            o["id"] = ofClass->id;
            children.push_back(JsonValue(std::move(o)));
        }
        for (const ClassNode& c : node.children)
            if (std::find(found.begin(), found.end(), &c) == found.end()) removedChildren.push_back(JsonValue(c.id));
        if (!children.empty()) out["children"] = JsonValue(std::move(children));
        if (!extra.empty()) out["extra"] = JsonValue(std::move(extra));
        if (!removedChildren.empty()) out["removedChildren"] = JsonValue(std::move(removedChildren));
    }

    void ClassLibrary::remapRefs(Scene& scene, EntityId root, const UuidMap& map)
    {
        ecs::Registry& reg = scene.registry();
        for (const auto& type : TypeRegistry::instance().types())
        {
            if (!type->isComponent || !hasRefs(*type)) continue;
            if (void* object = type->get(reg, root)) remapObject(*type, object, map);
        }
        if (auto* i = reg.tryGet<ClassInstanceComponent>(root); i && i->values.type()) remapObject(*i->values.type(), i->values.data(), map);
        for (const EntityId c : scene.childrenOf(root)) remapRefs(scene, c, map);
    }

    // ---- changing classes -------------------------------------------------------------------------------------------
    bool ClassLibrary::setClassJson(u64 classId, std::string json)
    {
        content::ClassAsset* asset = m_assets.entityClass(classId);
        if (!asset) return false;
        const auto parsed = JsonValue::parse(json);
        if (!parsed || (*parsed)["format"].asString() != "AcheronClass")
        {
            ACH_LOG_WARN("Classes", "'{}' was not changed: {}", asset->path, parsed ? std::string("not an Acheron class") : std::string(parsed.error()));
            return false;
        }
        asset->json = std::move(json);
        forget(classId);
        return true;
    }

    void ClassLibrary::forget(u64 classId)
    {
        std::erase_if(m_classes, [&](const auto& c) { return !c.second || std::binary_search(c.second->madeOf.begin(), c.second->madeOf.end(), classId); });
    }

    void ClassLibrary::forgetLogic(std::string_view logic)
    {
        std::vector<u64> users;
        for (const auto& [id, c] : m_classes) if (c && std::find(c->logic.begin(), c->logic.end(), logic) != c->logic.end()) users.push_back(id);
        for (const u64 id : users) forget(id);
    }

    u32 ClassLibrary::refresh(Scene& scene)
    {
        std::vector<EntityId> stale;
        scene.registry().each<ClassInstanceComponent>([&](EntityId e, const ClassInstanceComponent& i) {
            if (!i.missing.isNull()) stale.push_back(e);
            else if (i.resolved && find(i.cls.id) != i.resolved && templateOf(scene, e) == &i.resolved->root) stale.push_back(e);
        });
        u32 updated = 0;
        for (const EntityId e : stale)
        {
            if (!scene.isValid(e)) continue;  // went away with a part
            const ClassInstanceComponent before = scene.registry().get<ClassInstanceComponent>(e);
            if (!before.resolved)
            {
                // Its class is there again.
                if (!find(m_assets.resolve(before.missing["class"].asString(), AssetKind::Class))) continue;
                const EntityId parent = scene.parentOf(e);
                scene.destroyEntity(e);
                (void)load(scene, before.missing, parent, false, nullptr);
                ++updated;
                continue;
            }
            const auto after = find(before.cls.id);
            if (!after) continue;  // broken for now: the instance stays with the last state that worked
            UuidMap refs;
            const u64 uuid = scene.uuid(e);
            collectRefs(before.resolved->root, "", kTemplateRoot, uuid, "", refs);
            collectRefs(after->root, "", kTemplateRoot, uuid, "", refs);
            updateNode(scene, e, before.resolved->root, after->root, "", uuid, refs);
            scene.registry().get<ClassInstanceComponent>(e).resolved = after;
            ++updated;
        }
        if (updated) { scene.touch(); scene.updateTransforms(); }
        return updated;
    }

    void ClassLibrary::updateNode(Scene& scene, EntityId e, const ClassNode& before, const ClassNode& after, const std::string& path, u64 rootUuid,
                                  const UuidMap& refs)
    {
        ecs::Registry& reg = scene.registry();
        // A field the instance has not changed follows the class.
        const auto follow = [&](const FieldInfo& f, void* object, const void* old, const void* now) {
            if (equalInInstance(f, at(old, f), at(object, f), refs)) copyInstanceValue(f, at(object, f), at(now, f), refs);
        };
        for (const ComponentTemplate& c : after.components)
        {
            const ComponentTemplate* old = before.component(c.type);
            void* object = c.type->get(reg, e);
            if (object && old)
            {
                if (old->object != c.object) for (const FieldInfo& f : c.type->fields) follow(f, object, old->object.get(), c.object.get());
            }
            else if (!object && !old)
            {
                object = c.type->add(reg, e);
                c.type->assign(object, c.object.get());
                remapObject(*c.type, object, refs);
            }
        }
        for (const ComponentTemplate& c : before.components)
        {
            if (after.component(c.type)) continue;
            const void* object = c.type->get(reg, e);
            const bool untouched = object && std::all_of(c.type->fields.begin(), c.type->fields.end(), [&](const FieldInfo& f) {
                return equalInInstance(f, at(c.object.get(), f), at(object, f), refs); });
            if (untouched) c.type->remove(reg, e);
        }
        if (std::string& name = scene.name(e); !path.empty() && name == before.name) name = after.name;

        ClassInstanceComponent& self = reg.get<ClassInstanceComponent>(e);
        if (after.values.type())
        {
            DynamicObject values = after.values;
            remapObject(*values.type(), values.data(), refs);
            const TypeInfo* oldType = self.values.type();
            for (const FieldInfo& f : values.type()->fields)
            {
                const FieldInfo* o = oldType ? oldType->field(f.name) : nullptr;
                if (!o || o->type != f.type || o->isArray != f.isArray) continue;
                if (!equalInInstance(*o, at(before.values.data(), *o), at(self.values.data(), *o), refs))
                    reflect::copyValue(f, at(values.data(), f), at(self.values.data(), *o));
            }
            self.values = std::move(values);
        }
        if (after.cls) self.resolved = after.cls;

        const std::vector<EntityId> children = scene.childrenOf(e);
        const auto entityOf = [&](const std::string& id) {
            for (const EntityId c : children)
            {
                const auto* i = reg.tryGet<ClassInstanceComponent>(c);
                if (i && i->node == id) return c;
            }
            return ecs::kNullEntity;
        };
        for (const ClassNode& c : after.children)
        {
            const ClassNode* old = before.child(c.id);
            const EntityId child = entityOf(c.id);
            const bool sameClass = old && (old->cls ? old->cls->id : 0) == (c.cls ? c.cls->id : 0);
            if (scene.isValid(child) && sameClass) updateNode(scene, child, *old, c, join(path, c.id), rootUuid, refs);
            else if (scene.isValid(child) || !old)  // new, or of another class now; one that the instance removed stays away
            {
                if (scene.isValid(child)) scene.destroyEntity(child);
                (void)spawnNode(scene, c, c.cls, e, rootUuid, join(path, c.id), refs);
            }
        }
        for (const ClassNode& c : before.children)
        {
            if (after.child(c.id)) continue;
            if (const EntityId child = entityOf(c.id); scene.isValid(child)) scene.destroyEntity(child);
        }
    }

    EntityId ClassLibrary::part(const Scene& scene, EntityId root, std::string_view path)
    {
        if (!scene.isValid(root)) return ecs::kNullEntity;
        if (const EntityId e = scene.findByUuid(nodeUuid(scene.uuid(root), path)); scene.isValid(e)) return e;
        EntityId at = root;
        while (!path.empty())
        {
            const usize slash = path.find('/');
            const std::string_view name = path.substr(0, slash);
            path = slash == std::string_view::npos ? std::string_view() : path.substr(slash + 1);
            EntityId next = ecs::kNullEntity;
            for (const EntityId c : scene.childrenOf(at)) if (scene.registry().get<world::NameComponent>(c).name == name) { next = c; break; }
            if (!scene.isValid(next)) return ecs::kNullEntity;
            at = next;
        }
        return at == root ? ecs::kNullEntity : at;
    }

    void ClassLibrary::setDraftParts(u64 classId, std::vector<std::string> paths)
    {
        std::vector<std::string>& parts = m_draftParts[classId];
        if (parts == paths) return;
        parts = std::move(paths);
        if (const auto cls = find(classId))
        {
            cls->draftParts = parts;
            cls->compiled.reset();
        }
    }

    std::string ClassLibrary::describe(const Scene& scene, EntityId e, const std::string& name)
    {
        JsonValue::Object doc;
        UuidMap uuids;
        const auto* instance = scene.registry().tryGet<ClassInstanceComponent>(e);
        if (instance && instance->resolved)
        {
            doc = save(scene, e).asObject();
            doc["parent"] = doc["class"];
            UuidMap refs;
            collectRefs(instance->resolved->root, "", scene.uuid(e), kTemplateRoot, "", uuids);
        }
        else
        {
            JsonValue::Object plain = scene.serializeEntity(e, &m_assets.resolver()).asObject();
            uuids[scene.uuid(e)] = kTemplateRoot;
            doc["components"] = ownComponents(plain["components"], m_assets.resolver());
            doc["extra"]      = plain["children"];
        }
        for (const char* k : { "uuid", "class", "id" }) doc.erase(k);
        adoptExtras(doc, "", uuids, m_assets);

        // Where this one stands is not part of the kind.
        JsonValue::Object components = doc["components"].asObject();
        if (const auto t = components.find("Transform"); t != components.end())
        {
            JsonValue::Object transform = t->second.asObject();
            transform.erase("position");
            transform.erase("rotation");
            if (transform.empty()) components.erase(t);
            else t->second = JsonValue(std::move(transform));
        }
        doc.erase("components");
        if (!components.empty()) doc["components"] = JsonValue(std::move(components));

        std::unordered_map<std::string, std::string> text;
        JsonValue result(std::move(doc));
        PathMap paths;
        if (instance && instance->resolved) collectPaths(instance->resolved->root, "", paths);
        collectPaths(result, "", m_assets, paths);
        for (const auto& [from, to] : uuids)
        {
            const std::string number = hex(to);
            const auto it = paths.find(number);
            text[hex(from)] = it == paths.end() ? number : it->second;
        }
        replaceUuids(result, text);
        doc = result.asObject();
        doc["format"]  = "AcheronClass";
        doc["version"] = 1;
        doc["name"]    = name;
        return json::write(JsonValue(std::move(doc)), true);
    }

    EntityId ClassLibrary::instanceRoot(const Scene& scene, EntityId e)
    {
        for (; scene.isValid(e); e = scene.parentOf(e))
        {
            const auto* i = scene.registry().tryGet<ClassInstanceComponent>(e);
            if (!i) return ecs::kNullEntity;
            if (i->resolved || !i->missing.isNull()) return e;
        }
        return ecs::kNullEntity;
    }

    const ClassNode* ClassLibrary::templateOf(const Scene& scene, EntityId e, EntityId* top)
    {
        const auto* i = scene.isValid(e) ? scene.registry().tryGet<ClassInstanceComponent>(e) : nullptr;
        if (!i) return nullptr;
        if (!i->node.empty())
        {
            const ClassNode* above = templateOf(scene, scene.parentOf(e), top);
            if (const ClassNode* node = above ? above->child(i->node) : nullptr) return node;
        }
        if (!i->resolved) return nullptr;
        if (top) *top = e;
        return &i->resolved->root;
    }

    namespace
    {
        // The value of a field in the class, and the same field in the scene.
        struct FieldPair { const void* ofClass{ nullptr }; void* ofInstance{ nullptr }; ClassLibrary::UuidMap refs; };
        void collectParts(const Scene& scene, EntityId e, const std::string& path, ClassLibrary::UuidMap& out)
        {
            for (const EntityId c : scene.childrenOf(e))
            {
                const auto* i = scene.registry().tryGet<ClassInstanceComponent>(c);
                if (!i || i->node.empty()) continue;
                const std::string here = join(path, i->node);
                out[nodeUuid(kTemplateRoot, here)] = scene.uuid(c);
                collectParts(scene, c, here, out);
            }
        }

        FieldPair pairOf(const Scene& scene, EntityId e, const TypeInfo& type, const FieldInfo& f, bool& known)
        {
            FieldPair p;
            EntityId top;
            const ClassNode* node = ClassLibrary::templateOf(scene, e, &top);
            known = node != nullptr;
            if (!node) return p;
            auto& reg = const_cast<ecs::Registry&>(scene.registry());
            auto& self = reg.get<ClassInstanceComponent>(e);
            if (f.type == FieldType::Entity)
            {
                collectRefs(reg.get<ClassInstanceComponent>(top).resolved->root, "", kTemplateRoot, scene.uuid(top), "", p.refs);
                collectParts(scene, top, "", p.refs);  // on the class stage: parts the class is only getting now
            }
            if (self.values.type() == &type)
            {
                p.ofInstance = at(self.values.data(), f);
                if (node->values.type() == &type) p.ofClass = at(node->values.data(), f);
                return p;
            }
            if (void* object = type.get ? type.get(reg, e) : nullptr) p.ofInstance = at(object, f);
            if (const ComponentTemplate* c = node->component(&type)) p.ofClass = at(c->object.get(), f);
            return p;
        }
    }

    Origin ClassLibrary::origin(const Scene& scene, EntityId e, const TypeInfo& type, const FieldInfo& f)
    {
        bool known = false;
        const FieldPair p = pairOf(scene, e, type, f, known);
        if (!known || !p.ofInstance) return Origin::None;
        if (!p.ofClass) return Origin::Own;
        return equalInInstance(f, p.ofClass, p.ofInstance, p.refs) ? Origin::Inherited : Origin::Changed;
    }

    void ClassLibrary::resetField(Scene& scene, EntityId e, const TypeInfo& type, const FieldInfo& f)
    {
        bool known = false;
        const FieldPair p = pairOf(scene, e, type, f, known);
        if (p.ofInstance && p.ofClass) copyInstanceValue(f, p.ofInstance, p.ofClass, p.refs);
    }

    void ClassLibrary::unlink(Scene& scene, EntityId root)
    {
        scene.registry().remove<ClassInstanceComponent>(root);
        const std::vector<EntityId> children = scene.childrenOf(root);
        for (const EntityId c : children)
        {
            auto* i = scene.registry().tryGet<ClassInstanceComponent>(c);
            if (!i) continue;
            if (i->resolved || !i->missing.isNull()) i->node.clear();
            else unlink(scene, c);
        }
    }

    u64 loadClassFile(content::AssetDatabase& assets, const std::string& path)
    {
        std::string disk = path;
        std::ifstream f(disk, std::ios::binary);
        if (!f && std::filesystem::path(path).is_relative())
        {
            disk = assets.contentRoot() + path;
            f.open(disk, std::ios::binary);
        }
        if (!f) return 0;
        std::stringstream ss;
        ss << f.rdbuf();
        const auto parsed = JsonValue::parse(ss.str());
        if (!parsed || (*parsed)["format"].asString() != "AcheronClass")
        {
            ACH_LOG_WARN("Classes", "'{}' is not an Acheron class{}{}", disk, parsed ? "" : ": ", parsed ? "" : std::string(parsed.error()));
            return 0;
        }
        content::ClassAsset c{};
        c.name     = (*parsed)["name"].asString();
        c.filePath = disk;
        c.json     = ss.str();
        return assets.addClass(path, std::move(c));
    }

    // ---- drafts -----------------------------------------------------------------------------------------------------
    EntityId ClassLibrary::spawnWith(Scene& scene, u64 classId, const JsonValue& json)
    {
        const auto cls = find(classId);
        if (!cls) return ecs::kNullEntity;
        ClassNode node = cls->root;
        std::vector<u64> stack;
        applyDifference(node, json, "", false, stack, nullptr);
        const u64 uuid = Scene::newUuid();
        UuidMap refs;
        collectRefs(cls->root, "", kTemplateRoot, uuid, "", refs);
        collectRefs(node, "", kTemplateRoot, uuid, "", refs);
        const EntityId e = spawnNode(scene, node, cls, ecs::kNullEntity, uuid, "", refs);
        scene.updateTree(e);
        return e;
    }

    namespace
    {
        constexpr const char* kHeadKeys[] = { "format", "version", "name", "parent", "abstract", "settings", "properties" };
    }

    EntityId ClassDraft::open(content::AssetDatabase& assets, Scene& scene, u64 classId, ClassDraft& out)
    {
        const content::ClassAsset* asset = assets.entityClass(classId);
        const auto parsed = asset ? JsonValue::parse(asset->json) : JsonValue::parse("{}");
        if (!asset || !parsed) return ecs::kNullEntity;
        JsonValue::Object head, rest = parsed->asObject();
        for (const char* k : kHeadKeys)
        {
            if (rest.contains(k)) head[k] = rest[k];
            rest.erase(k);
        }
        out.classId = classId;
        out.name    = asset->name;
        content::ClassAsset draft{};
        draft.name  = asset->name;
        draft.json  = json::write(JsonValue(std::move(head)), false);
        out.draftId = assets.addClass(std::string(kDraftPrefix) + asset->path, std::move(draft));
        const EntityId e = assets.classLibrary().spawnWith(scene, out.draftId, JsonValue(std::move(rest)));
        if (scene.isValid(e))
        {
            out.rootUuid = scene.uuid(e);
            out.syncParts(assets, scene);
        }
        else out.close(assets);
        return e;
    }

    void ClassDraft::close(content::AssetDatabase& assets)
    {
        assets.classLibrary().setDraftParts(draftId, {});
        assets.removeClass(draftId);
        *this = {};
    }

    JsonValue::Object ClassDraft::head(content::AssetDatabase& assets) const
    {
        const content::ClassAsset* asset = assets.entityClass(draftId);
        const auto parsed = JsonValue::parse(asset ? asset->json : std::string("{}"));
        return parsed ? parsed->asObject() : JsonValue::Object{};
    }

    void ClassDraft::setHead(content::AssetDatabase& assets, Scene& scene, JsonValue::Object head)
    {
        if (assets.classLibrary().setClassJson(draftId, json::write(JsonValue(std::move(head)), false))) (void)assets.classLibrary().refresh(scene);
    }

    void ClassDraft::bake(content::AssetDatabase& assets, Scene& scene)
    {
        const auto now = JsonValue::parse(text(assets, scene));
        if (!now || !now->contains("properties")) return;
        JsonValue::Object h = head(assets);
        h["properties"] = (*now)["properties"];
        setHead(assets, scene, std::move(h));
    }

    void ClassDraft::syncParts(content::AssetDatabase& assets, const Scene& scene) const
    {
        std::vector<std::string> paths;
        const auto collect = [&](const auto& self, EntityId e, const std::string& above) -> void {
            for (const EntityId c : scene.childrenOf(e))
            {
                const auto* i = scene.registry().tryGet<ClassInstanceComponent>(c);
                paths.push_back(join(above, i && !i->node.empty() ? i->node : scene.registry().get<world::NameComponent>(c).name));
                if (!i || i->cls.id == 0) self(self, c, std::string(paths.back()));  // the parts of another class are its own business
            }
        };
        if (const EntityId e = root(scene); scene.isValid(e)) collect(collect, e, "");
        assets.classLibrary().setDraftParts(draftId, std::move(paths));
    }

    std::string ClassDraft::text(content::AssetDatabase& assets, const Scene& scene) const
    {
        const auto parsed = JsonValue::parse(assets.classLibrary().describe(scene, root(scene), name));
        JsonValue::Object doc = parsed ? parsed->asObject() : JsonValue::Object{};
        doc.erase("parent");
        JsonValue::Object values = doc["values"].asObject();
        for (const auto& [k, v] : head(assets)) if (k != "properties") doc[k] = v;
        JsonValue::Array properties;
        const JsonValue::Object h = head(assets);
        if (const auto it = h.find("properties"); it != h.end())
        {
            for (const JsonValue& p : it->second.asArray())
            {
                JsonValue::Object o = p.asObject();
                if (const auto v = values.find(o["name"].asString()); v != values.end())
                {
                    o["default"] = v->second;
                    values.erase(v);
                }
                properties.push_back(JsonValue(std::move(o)));
            }
        }
        if (!properties.empty()) doc["properties"] = JsonValue(std::move(properties));
        doc.erase("values");
        if (!values.empty()) doc["values"] = JsonValue(std::move(values));
        doc["name"] = name;
        return json::write(JsonValue(std::move(doc)), true);
    }
}
