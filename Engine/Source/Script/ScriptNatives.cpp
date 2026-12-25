#include "ScriptNatives.h"
#include "ScriptVm.h"
#include "../Physics/World.h"
#include <Acheron/Audio/SpatialAudio.h>
#include <Acheron/Game/Texts.h>
#include <Acheron/Entity/EntityRuntime.h>
#include <Acheron/Game/GameServices.h>
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Physics/PhysicsRules.h>
#include <Acheron/Physics/SimPhysics.h>
#include <Acheron/World/Breaking.h>
#include <Acheron/Mind/Mind.h>
#include <Acheron/Story/Story.h>
#include <Acheron/Platform/AppWindow.h>
#include <Acheron/Anim/AnimGraphAsset.h>
#include <Acheron/Anim/AnimRuntime.h>
#include <Acheron/Platform/InputMap.h>
#include <Acheron/Anim/BodyPlacement.h>
#include <Acheron/Anim/Face.h>
#include <Acheron/Anim/DynamicBones.h>
#include <Acheron/Anim/Ragdoll.h>
#include <Acheron/VFX/Effect.h>
#include <Acheron/World/Building.h>
#include <Acheron/World/CameraShake.h>
#include <Acheron/World/Combat.h>
#include <Acheron/World/Hero.h>
#include <Acheron/World/Morph.h>
#include <Acheron/World/Navigation.h>
#include <Acheron/World/Prefab.h>
#include <Acheron/World/Scene.h>
#include <Acheron/World/Sprites.h>
#include <Acheron/World/Terrain.h>
#include <Acheron/World/WorldMap.h>
#include <Acheron/Net/NetServices.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <unordered_map>

namespace acheron::script
{
    using ecs::EntityId;
    using namespace world;
    using C = NativeCall;

    namespace
    {
        template <typename T>
        T* get(C& c, EntityId e) { return c.host.scene->registry().tryGet<T>(e); }

        // The entity and everything below it: a character is several entities (body, eyes, clothes).
        template <typename F>
        void eachBelow(C& c, F&& fn)
        {
            std::vector<EntityId> todo{ c.self };
            for (usize i = 0; i < todo.size(); ++i)
            {
                const EntityId e = todo[i];
                if (!c.host.scene->isValid(e)) continue;
                const std::vector<EntityId>& children = c.host.scene->childrenOf(e);
                todo.insert(todo.end(), children.begin(), children.end());
                fn(e);
            }
        }

        // An entity given as itself or by name.
        EntityId entityOf(C& c, usize i)
        {
            if (i >= c.args.size()) return ecs::kNullEntity;
            return c.args[i].isString() ? c.host.scene->findByName(c.args[i].string()) : c.args[i].toEntity();
        }

        DVec3 worldPosition(C& c, EntityId e) { return c.host.scene->transform(e).worldPosition; }

        // Of a point, or of an entity.
        DVec3 pointOf(C& c, usize i)
        {
            const EntityId e = c.args[i].kind() == ValueKind::Entity ? c.args[i].toEntity() : ecs::kNullEntity;
            return c.host.scene->isValid(e) ? worldPosition(c, e) : DVec3(c.vec(i));
        }

        f64 random01(C& c)
        {
            c.instance.random = c.instance.random * 1664525u + 1013904223u;
            return static_cast<f64>(c.instance.random & 0xFFFFFFu) / 16777215.0;
        }

        std::vector<Value>* list(C& c)
        {
            if (!c.args.empty() && c.args[0].kind() == ValueKind::List) return &c.args[0].items();
            c.error = "this needs a list";
            return nullptr;
        }

        u64 effectOf(C& c, usize i)
        {
            if (i < c.args.size() && c.args[i].kind() == ValueKind::Asset) return c.args[i].assetId();
            const std::string name = c.text(i);
            for (const u64 id : c.host.assets->effects())
                if (const content::EffectAsset* a = c.host.assets->effect(id); a && (a->path == name || a->name == name)) return id;
            return c.host.assets->resolve(name.find('/') != std::string::npos ? name : "Content/Effects/" + name + std::string(vfx::kEffectExtension), reflect::AssetKind::Effect);
        }

        // T25.6: a sound, music, or a plain file; by name or path.
        u64 soundOf(C& c, usize i)
        {
            if (i < c.args.size() && c.args[i].kind() == ValueKind::Asset) return c.args[i].assetId();
            const std::string name = c.text(i);
            for (const u64 id : c.host.assets->sounds())
                if (const content::SoundAsset* a = c.host.assets->sound(id); a && (a->path == name || a->name == name)) return id;
            return c.host.assets->resolve(name.find('/') != std::string::npos ? name : "Content/Audio/" + name + std::string(audio::kSoundExtension), reflect::AssetKind::Sound);
        }

        // T26.1
        u64 weatherOf(C& c, usize i)
        {
            if (i < c.args.size() && c.args[i].kind() == ValueKind::Asset) return c.args[i].assetId();
            return findWeather(*c.host.assets, c.text(i));
        }

        u64 classOf(C& c, usize i)
        {
            if (i < c.args.size() && c.args[i].kind() == ValueKind::Asset) return c.args[i].assetId();
            const std::string name = c.text(i);
            for (const u64 id : c.host.assets->entityClasses())
                if (const content::ClassAsset* a = c.host.assets->entityClass(id); a && (a->path == name || a->name == name)) return id;
            return name.find('/') != std::string::npos || name.ends_with(".achclass") ? c.host.assets->resolve(name, reflect::AssetKind::Class) : 0;
        }

        // Argument i is a class asset, a path or a name. By name every class of that name counts, wherever its file is.
        bool isOfClass(C& c, EntityId e, usize i)
        {
            const auto* inst = get<entity::ClassInstanceComponent>(c, e);
            if (!inst || !inst->cls.isValid() || !inst->resolved || i >= c.args.size()) return false;
            if (c.args[i].kind() == ValueKind::Asset) return inst->resolved->isA(c.args[i].assetId());
            const std::string name = c.text(i);
            for (const entity::EntityClass* k = inst->resolved.get(); k; k = k->parent.get()) if (k->name == name || k->path == name) return true;
            return false;
        }

        const reflect::TypeInfo* componentType(C& c, usize i)
        {
            const reflect::TypeInfo* t = reflect::TypeRegistry::instance().find(c.text(i));
            if (t && t->isComponent) return t;
            c.error = std::format("there is no component '{}'", c.text(i));
            return nullptr;
        }

        void number(C& c, f64 v) { c.result = Value(v); }
        f64 round(f64 v) { return std::floor(v + 0.5); }
        void turnTo(C& c, const DVec3& target)
        {
            const Vec3 to = (target - worldPosition(c, c.self)).toFloat();
            if (to.lengthSq() < 1e-8f) return;
            const Vec3 d = to.normalized();
            const EntityId parent = c.host.scene->parentOf(c.self);
            Quat q = Quat::fromEulerRadians({ -std::asin(std::clamp(d.y, -1.0f, 1.0f)), std::atan2(d.x, d.z), 0.0f });
            for (EntityId p = parent; c.host.scene->isValid(p); p = c.host.scene->parentOf(p)) q = c.host.scene->transform(p).rotation.conjugate() * q;
            c.host.scene->transform(c.self).rotation = q.normalized();
        }

        void morph(C& c, bool set)
        {
            const std::string target = c.text(0);
            f32 found = 0.0f;
            eachBelow(c, [&](EntityId e) {
                const auto* mr = get<MeshRendererComponent>(c, e);
                const content::MeshAsset* mesh = mr ? c.host.assets->mesh(mr->mesh.id) : nullptr;
                if (!mesh || std::none_of(mesh->morphs.begin(), mesh->morphs.end(), [&](const content::MorphTarget& t) { return t.name == target; })) return;
                auto* mc = get<MorphComponent>(c, e);
                if (!set) { if (mc) found = drivenMorph(*mc, target); return; }
                if (!mc) mc = &c.host.scene->registry().emplace<MorphComponent>(e);
                driveMorph(*mc, target, c.real(1));
            });
            if (!set) number(c, found);
        }

        u64 clipOf(C& c, usize i) { return c.args[i].kind() == ValueKind::Asset ? c.args[i].assetId() : c.host.assets->resolve(c.text(i), reflect::AssetKind::AnimClip); }

        // T25.7: with several players, what the one does whose character this is or belongs to. Anything else sees all of them.
        const CharacterControllerComponent* playerOf(C& c)
        {
            for (EntityId e = c.self; c.host.scene->isValid(e); e = c.host.scene->parentOf(e)) if (const auto* cc = get<CharacterControllerComponent>(c, e)) return cc;
            return nullptr;
        }
        const platform::InputState* inputOf(C& c)
        {
            if (!c.host.input || !c.host.input->players) return c.host.input;
            const CharacterControllerComponent* cc = playerOf(c);
            return cc ? c.host.input->of(cc->player) : c.host.input;
        }

        // Keys and left stick, turned with the camera, as SimPhysics does it for the walking itself.
        Vec3 wishDirection(C& c)
        {
            const platform::InputState* in = inputOf(c);
            if (!in) return {};
            const CharacterControllerComponent* cc = playerOf(c);
            const Vec3 looks = cc ? c.host.input->forwardOf(cc->player, c.host.cameraForward) : c.host.cameraForward;
            Vec3 ahead{ looks.x, 0.0f, looks.z };
            ahead = ahead.lengthSq() > 1e-6f ? ahead.normalized() : Vec3{ 0, 0, 1 };
            const Vec3 right{ ahead.z, 0.0f, -ahead.x };
            const Vec2 way = in->actions().value(*in, "Move");
            return ahead * way.y + right * way.x;
        }

        // T21.7. Scripts of old Script components have neither.
        entity::EntityRuntime* runtimeOf(C& c)
        {
            if (!c.host.runtime) c.error = "only the script of a class can do this";
            return c.host.runtime;
        }
        game::GameServices* gameOf(C& c)
        {
            auto* r = runtimeOf(c);
            if (r && !r->game) c.error = "there is no game here that could do this";
            return r ? r->game : nullptr;
        }
        story::StorySystem* storyOf(C& c)
        {
            auto* r = runtimeOf(c);
            if (r && !r->story) c.error = "there is no game here that could tell a story";
            return r ? r->story : nullptr;
        }
        // Only the values, in their order: what setUiList() takes.
        Value rowsOf(const std::vector<game::GameServices::ScreenRow>& rows)
        {
            std::vector<Value> out;
            for (const auto& row : rows)
            {
                std::vector<Value> line;
                for (const auto& [name, v] : row) line.push_back(std::visit([](const auto& x) { return Value(x); }, v));
                out.push_back(Value::list(std::move(line)));
            }
            return Value::list(std::move(out));
        }

        game::FactValue factOf(C& c, usize i)
        {
            const Value& v = c.args[i];
            if (v.kind() == ValueKind::Bool) return v.boolean();
            if (v.kind() == ValueKind::Number) return v.number();
            if (v.kind() == ValueKind::String) return v.string();
            c.error = "a fact is yes or no, a number or a text";
            return false;
        }

        const Native kNatives[] = {
            // ---- numbers ----
            { "sin", 1, 1, false, [](C& c) { number(c, std::sin(c.number(0))); }, "sin(radians)" },
            { "cos", 1, 1, false, [](C& c) { number(c, std::cos(c.number(0))); }, "cos(radians)" },
            { "tan", 1, 1, false, [](C& c) { number(c, std::tan(c.number(0))); }, "tan(radians)" },
            { "asin", 1, 1, false, [](C& c) { number(c, std::asin(std::clamp(c.number(0), -1.0, 1.0))); }, "asin(x)" },
            { "acos", 1, 1, false, [](C& c) { number(c, std::acos(std::clamp(c.number(0), -1.0, 1.0))); }, "acos(x)" },
            { "atan2", 2, 2, false, [](C& c) { number(c, std::atan2(c.number(0), c.number(1))); }, "atan2(y, x)" },
            { "radians", 1, 1, false, [](C& c) { number(c, c.number(0) * 3.14159265358979323846 / 180.0); }, "radians(degrees)" },
            { "degrees", 1, 1, false, [](C& c) { number(c, c.number(0) * 180.0 / 3.14159265358979323846); }, "degrees(radians)" },
            { "sqrt", 1, 1, false, [](C& c) { number(c, std::sqrt((std::max)(0.0, c.number(0)))); }, "sqrt(x)" },
            { "pow", 2, 2, false, [](C& c) { number(c, std::pow(c.number(0), c.number(1))); }, "pow(x, power)" },
            { "exp", 1, 1, false, [](C& c) { number(c, std::exp(c.number(0))); }, "exp(x)" },
            { "abs", 1, 1, false, [](C& c) { number(c, std::abs(c.number(0))); }, "abs(x)" },
            { "sign", 1, 1, false, [](C& c) { number(c, c.number(0) > 0.0 ? 1.0 : (c.number(0) < 0.0 ? -1.0 : 0.0)); }, "sign(x): -1, 0 or 1" },
            { "floor", 1, 1, false, [](C& c) { number(c, std::floor(c.number(0))); }, "floor(x)" },
            { "ceil", 1, 1, false, [](C& c) { number(c, std::ceil(c.number(0))); }, "ceil(x)" },
            { "round", 1, 1, false, [](C& c) { number(c, round(c.number(0))); }, "round(x)" },
            { "min", 2, 2, false, [](C& c) { number(c, (std::min)(c.number(0), c.number(1))); }, "min(a, b)" },
            { "max", 2, 2, false, [](C& c) { number(c, (std::max)(c.number(0), c.number(1))); }, "max(a, b)" },
            { "clamp", 3, 3, false, [](C& c) { number(c, (std::max)(c.number(1), (std::min)(c.number(0), c.number(2)))); }, "clamp(x, low, high)" },
            { "lerp", 3, 3, false, [](C& c) {
                const f64 t = c.number(2);
                if (c.args[0].kind() == ValueKind::Vec3 || c.args[1].kind() == ValueKind::Vec3) c.result = Value(c.vec(0) * static_cast<f32>(1.0 - t) + c.vec(1) * static_cast<f32>(t));
                else number(c, c.number(0) * (1.0 - t) + c.number(1) * t); }, "lerp(a, b, t)" },
            { "smoothstep", 3, 3, false, [](C& c) {
                const f64 range = c.number(1) - c.number(0), t = std::clamp(range != 0.0 ? (c.number(2) - c.number(0)) / range : 0.0, 0.0, 1.0);
                number(c, t * t * (3.0 - 2.0 * t)); }, "smoothstep(low, high, x)" },
            { "approach", 3, 3, false, [](C& c) {
                if (c.args[0].kind() == ValueKind::Vec3)
                {
                    const Vec3 way = c.vec(1) - c.vec(0);
                    const f32 length = way.length();
                    c.result = Value(length <= c.real(2) ? c.vec(1) : c.vec(0) + way * (c.real(2) / length));
                    return;
                }
                const f64 way = c.number(1) - c.number(0);
                number(c, std::abs(way) <= c.number(2) ? c.number(1) : c.number(0) + (way > 0.0 ? c.number(2) : -c.number(2))); }, "approach(from, to, most): a step towards 'to'" },
            { "rand", 0, 0, false, [](C& c) { number(c, random01(c)); }, "rand(): 0 to 1" },
            { "random", 2, 2, false, [](C& c) { number(c, c.number(0) + (c.number(1) - c.number(0)) * random01(c)); }, "random(low, high)" },
            { "time", 0, 0, false, [](C& c) { number(c, c.host.time); }, "time(): seconds since play began" },
            // ---- vec3 ----
            { "vec3", 1, 3, false, [](C& c) { c.result = c.args.size() == 1 ? Value(c.vec(0)) : Value(Vec3{ c.real(0), c.real(1), c.real(2) }); }, "vec3(x, y, z)" },
            { "length", 1, 1, false, [](C& c) { number(c, c.vec(0).length()); }, "length(v)" },
            { "normalize", 1, 1, false, [](C& c) { c.result = Value(c.vec(0).normalized()); }, "normalize(v)" },
            { "dot", 2, 2, false, [](C& c) { number(c, Vec3::dot(c.vec(0), c.vec(1))); }, "dot(a, b)" },
            { "cross", 2, 2, false, [](C& c) { c.result = Value(Vec3::cross(c.vec(0), c.vec(1))); }, "cross(a, b)" },
            { "distance", 2, 2, false, [](C& c) { number(c, (pointOf(c, 1) - pointOf(c, 0)).length()); }, "distance(a, b): of points or entities" },
            // ---- text and lists ----
            { "str", 1, 1, false, [](C& c) { c.result = Value(c.text(0)); }, "str(x): as text" },
            { "count", 1, 1, false, [](C& c) { number(c, c.args[0].isString() ? static_cast<f64>(c.args[0].string().size()) : (list(c) ? static_cast<f64>(list(c)->size()) : 0.0)); }, "count(list)" },
            { "add", 2, 2, false, [](C& c) { if (auto* l = list(c)) l->push_back(c.args[1]); }, "add(list, x)" },
            { "insert", 3, 3, false, [](C& c) { if (auto* l = list(c)) l->insert(l->begin() + static_cast<std::ptrdiff_t>(std::clamp(c.number(1), 0.0, static_cast<f64>(l->size()))), c.args[2]); }, "insert(list, index, x)" },
            { "remove", 2, 2, false, [](C& c) { if (auto* l = list(c)) number(c, static_cast<f64>(std::erase(*l, Value(c.args[1])))); }, "remove(list, x): how many went" },
            { "removeAt", 2, 2, false, [](C& c) {
                auto* l = list(c);
                if (!l) return;
                if (const f64 i = c.number(1, -1.0); i >= 0.0 && i < static_cast<f64>(l->size())) { c.result = (*l)[static_cast<usize>(i)]; l->erase(l->begin() + static_cast<std::ptrdiff_t>(i)); }
                else c.error = "there is no such element"; }, "removeAt(list, index): what was there" },
            { "clear", 1, 1, false, [](C& c) { if (auto* l = list(c)) l->clear(); }, "clear(list)" },
            { "indexOf", 2, 2, false, [](C& c) {
                if (auto* l = list(c)) { const auto it = std::find(l->begin(), l->end(), c.args[1]); number(c, it == l->end() ? -1.0 : static_cast<f64>(it - l->begin())); } }, "indexOf(list, x): -1 = not there" },
            { "contains", 2, 2, false, [](C& c) {
                if (c.args[0].isString()) c.result = Value(c.args[0].string().find(c.text(1)) != std::string::npos);
                else if (auto* l = list(c)) c.result = Value(std::find(l->begin(), l->end(), c.args[1]) != l->end()); }, "contains(list or text, x)" },
            { "pick", 1, 1, false, [](C& c) { if (auto* l = list(c); l && !l->empty()) c.result = (*l)[(std::min)(static_cast<usize>(random01(c) * static_cast<f64>(l->size())), l->size() - 1)]; }, "pick(list): any of its elements" },
            { "log", 0, 16, false, [](C& c) {
                std::string out;
                for (usize i = 0; i < c.args.size(); ++i) out += (i ? " " : "") + c.args[i].toString();
                const EntityId self = c.instance.self();
                ACH_LOG_INFO("Script", "[{}] {}", c.host.scene->isValid(self) ? c.host.scene->name(self) : "?", out); }, "log(...): into the console" },

            // ---- entities ----
            { "getName", 0, 0, true, [](C& c) { c.result = Value(c.host.scene->name(c.self)); }, "getName()" },
            { "isValid", 1, 1, false, [](C& c) { c.result = Value(c.host.scene->isValid(c.args[0].toEntity())); }, "isValid(entity): it still exists" },
            { "findEntity", 1, 1, false, [](C& c) { c.result = Value(c.host.scene->findByName(c.text(0))); }, "findEntity(name): nil if none" },
            { "part", 1, 1, true, [](C& c) { c.result = Value(entity::ClassLibrary::part(*c.host.scene, c.self, c.text(0))); }, "part(path): of its class, like \"Panel/Handle\"" },
            { "parent", 0, 0, true, [](C& c) { c.result = Value(c.host.scene->parentOf(c.self)); }, "parent()" },
            { "children", 0, 0, true, [](C& c) {
                std::vector<Value> out;
                for (const EntityId e : c.host.scene->childrenOf(c.self)) out.emplace_back(e);
                c.result = Value::list(std::move(out)); }, "children()" },
            { "attachTo", 1, 1, true, [](C& c) {
                const EntityId to = c.args[0].toEntity();
                if (to == c.self || (c.host.scene->isValid(to) && c.host.scene->isAncestor(c.self, to))) c.error = "an entity cannot hang on itself";
                else c.host.scene->setParent(c.self, to); }, "attachTo(entity): stays where it is; nil = on its own" },
            { "isA", 1, 1, true, [](C& c) { c.result = Value(isOfClass(c, c.self, 0)); }, "isA(class): also of a class made from it" },
            { "findAll", 1, 2, false, [](C& c) {
                std::vector<std::pair<f64, EntityId>> found;
                const EntityId self = c.instance.self();
                const f64 radius = c.number(1, 1e30);
                c.host.scene->registry().each<entity::ClassInstanceComponent>([&](EntityId e, const entity::ClassInstanceComponent&) {
                    if (!isOfClass(c, e, 0)) return;
                    const f64 d = (worldPosition(c, e) - worldPosition(c, self)).length();
                    if (d <= radius) found.emplace_back(d, e); });
                std::sort(found.begin(), found.end(), [&](const auto& a, const auto& b) { return a.first != b.first ? a.first < b.first : c.host.scene->uuid(a.second) < c.host.scene->uuid(b.second); });
                std::vector<Value> out;
                for (const auto& [d, e] : found) out.emplace_back(e);
                c.result = Value::list(std::move(out)); }, "findAll(class, radius): the nearest first" },
            { "has", 1, 1, true, [](C& c) { if (const auto* t = componentType(c, 0)) c.result = Value(t->get(c.host.scene->registry(), c.self) != nullptr); }, "has(component)" },
            { "addComponent", 1, 1, true, [](C& c) { if (const auto* t = componentType(c, 0); t && !t->get(c.host.scene->registry(), c.self)) { (void)t->add(c.host.scene->registry(), c.self); c.host.scene->touch(); } }, "addComponent(component)" },
            { "removeComponent", 1, 1, true, [](C& c) {
                const auto* t = componentType(c, 0);
                if (t && t->name == "Transform") c.error = "every entity has a Transform";
                else if (t) { t->remove(c.host.scene->registry(), c.self); c.host.scene->touch(); } }, "removeComponent(component)" },
            { "spawn", 2, 4, false, [](C& c) {
                const u64 id = classOf(c, 0);
                if (!id) { c.error = std::format("there is no class '{}'", c.text(0)); return; }
                const EntityId parent = c.args.size() > 3 ? c.args[3].toEntity() : ecs::kNullEntity;
                c.result = Value(c.host.runtime ? c.host.runtime->spawn(id, pointOf(c, 1), Quat::fromEulerDegrees(c.vec(2)), parent)
                                                : c.host.assets->classLibrary().spawn(*c.host.scene, id, pointOf(c, 1), Quat::fromEulerDegrees(c.vec(2)), parent)); }, "spawn(class, position, rotation, parent)" },
            { "spawnPrefab", 2, 2, false, [](C& c) { c.result = Value(world::instantiatePrefab(*c.host.scene, *c.host.assets, c.host.assets->resolve(c.text(0), reflect::AssetKind::Prefab), c.vec(1))); }, "spawnPrefab(path, position)" },
            { "destroy", 0, 0, true, [](C& c) { if (c.host.runtime) c.host.runtime->destroy(c.self); else if (c.host.doomed) c.host.doomed->push_back(c.self); }, "destroy(): at the end of the frame" },
            { "destroySelf", 0, 0, true, [](C& c) { if (c.host.runtime) c.host.runtime->destroy(c.self); else if (c.host.doomed) c.host.doomed->push_back(c.self); }, "destroySelf(): at the end of the frame" },

            // ---- where it is ----
            { "getPos", 0, 0, true, [](C& c) { c.result = Value(c.host.scene->transform(c.self).position.toFloat()); }, "getPos(): below its parent" },
            { "setPos", 1, 1, true, [](C& c) { c.host.scene->transform(c.self).position = c.vec(0); }, "setPos(v)" },
            { "worldPos", 0, 0, true, [](C& c) { c.result = Value(worldPosition(c, c.self).toFloat()); }, "worldPos()" },
            { "getEntityPos", 1, 1, false, [](C& c) { const EntityId e = entityOf(c, 0); c.result = Value(c.host.scene->isValid(e) ? worldPosition(c, e).toFloat() : Vec3{}); }, "getEntityPos(entity)" },
            { "translate", 1, 1, true, [](C& c) { c.host.scene->transform(c.self).position += c.vec(0); }, "translate(v)" },
            { "getRot", 0, 0, true, [](C& c) { c.result = Value(c.host.scene->transform(c.self).rotation.toEulerDegrees()); }, "getRot(): degrees" },
            { "setRot", 1, 1, true, [](C& c) { c.host.scene->transform(c.self).rotation = Quat::fromEulerDegrees(c.vec(0)); }, "setRot(degrees)" },
            { "rotate", 2, 2, true, [](C& c) {
                Quat& q = c.host.scene->transform(c.self).rotation;
                q = (Quat::fromAxisAngle(c.vec(0).normalized(), c.real(1) * kDegToRad) * q).normalized(); }, "rotate(axis, degrees)" },
            { "getScale", 0, 0, true, [](C& c) { c.result = Value(c.host.scene->transform(c.self).scale); }, "getScale()" },
            { "setScale", 1, 1, true, [](C& c) { c.host.scene->transform(c.self).scale = c.vec(0); }, "setScale(v)" },
            { "getForward", 0, 0, true, [](C& c) { c.result = Value(c.host.scene->transform(c.self).rotation.rotate({ 0, 0, 1 })); }, "getForward()" },
            { "getUp", 0, 0, true, [](C& c) { c.result = Value(c.host.scene->transform(c.self).rotation.rotate({ 0, 1, 0 })); }, "getUp()" },
            { "getRight", 0, 0, true, [](C& c) { c.result = Value(c.host.scene->transform(c.self).rotation.rotate({ 1, 0, 0 })); }, "getRight()" },
            { "turnTo", 1, 1, true, [](C& c) { turnTo(c, pointOf(c, 0)); }, "turnTo(point or entity)" },
            { "vectorTo", 1, 1, true, [](C& c) { c.result = Value((pointOf(c, 0) - worldPosition(c, c.self)).toFloat()); }, "vectorTo(point or entity): from here to there" },
            { "worldRot", 0, 0, true, [](C& c) {
                Quat q = c.host.scene->transform(c.self).rotation;
                for (EntityId p = c.host.scene->parentOf(c.self); c.host.scene->isValid(p); p = c.host.scene->parentOf(p)) q = c.host.scene->transform(p).rotation * q;
                c.result = Value(q.toEulerDegrees()); }, "worldRot(): degrees" },
            { "instance", 0, 0, true, [](C& c) {
                const EntityId e = entity::ClassLibrary::instanceRoot(*c.host.scene, c.self);
                c.result = Value(c.host.scene->isValid(e) ? e : c.self); }, "instance(): the instance of a class this entity is a part of, or itself" },
            { "distanceTo", 1, 1, true, [](C& c) { number(c, (pointOf(c, 0) - worldPosition(c, c.self)).length()); }, "distanceTo(point or entity)" },

            // ---- physics ----
            { "addForce", 1, 1, true, [](C& c) { if (auto* rb = get<RigidBodyComponent>(c, c.self)) { rb->forceAccum += c.vec(0); rb->sleeping = false; } }, "addForce(v)" },
            { "addImpulse", 1, 2, true, [](C& c) {
                if (c.args.size() < 2) { (void)physics::SimPhysics::push(*c.host.scene, c.self, c.vec(0)); return; }
                const DVec3 at = pointOf(c, 1);
                (void)physics::SimPhysics::push(*c.host.scene, c.self, c.vec(0), &at); }, "addImpulse(v, point): Ns, on its middle or on a point of the world" },
            { "setVelocity", 1, 1, true, [](C& c) { if (auto* rb = get<RigidBodyComponent>(c, c.self)) { rb->linearVelocity = c.vec(0); rb->sleeping = false; } }, "setVelocity(v)" },
            { "getVelocity", 0, 0, true, [](C& c) { const auto* rb = get<RigidBodyComponent>(c, c.self); c.result = Value(rb ? rb->linearVelocity : Vec3{}); }, "getVelocity()" },
            // T25.1
            { "setSpin", 1, 1, true, [](C& c) { if (auto* rb = get<RigidBodyComponent>(c, c.self)) { rb->angularVelocity = c.vec(0) * kDegToRad; rb->sleeping = false; } }, "setSpin(v): degrees per second around x, y, z" },
            { "getSpin", 0, 0, true, [](C& c) { const auto* rb = get<RigidBodyComponent>(c, c.self); c.result = Value(rb ? rb->angularVelocity * (1.0f / kDegToRad) : Vec3{}); }, "getSpin(): degrees per second" },
            { "getMass", 0, 0, true, [](C& c) { number(c, physics::SimPhysics::mass(*c.host.scene, c.self)); }, "getMass(): kg" },
            { "explode", 3, 4, true, [](C& c) { number(c, physics::SimPhysics::explode(*c.host.scene, pointOf(c, 0), c.real(1), c.real(2), c.real(3, 0.3f), c.self)); }, "explode(point, radius, impulse, upward): pushes everything around away, Ns; how many" },
            { "breakAt", 2, 4, true, [](C& c) {  // T25.9
                const Value* push = c.args.size() > 3 ? &c.args[3] : nullptr;
                number(c, world::breakAt(*c.host.scene, { pointOf(c, 0), c.real(1), c.real(2, 0.0f), push ? pointOf(c, 3).toFloat() : Vec3{}, 0.0f })); },
                "breakAt(point, damage, radius, push): damages everything Breakable around a point; radius 0: as far as the damage goes; push: how fast the pieces go, m/s; how many" },
            { "shatter", 0, 0, true, [](C& c) {
                const EntityId e = world::breakableOf(*c.host.scene, c.self);
                if (c.host.scene->isValid(e)) (void)world::breakAt(*c.host.scene, { worldPosition(c, e), 1e12f, 1e6f, {}, 0.0f }, e); }, "shatter(): something Breakable falls into all of its pieces" },
            { "brokenShare", 0, 0, true, [](C& c) { number(c, world::brokenShare(*c.host.scene, world::breakableOf(*c.host.scene, c.self))); }, "brokenShare(): 0 to 1, how much of something Breakable came off" },
            { "entitiesIn", 2, 3, true, [](C& c) {
                physics::QueryShape ball;
                ball.radius = c.real(1);
                physics::QueryFilter filter;
                filter.ignore = c.self;
                filter.ignoreParts = true;
                if (c.args.size() > 2) { const u32 l = physics::rules().layer(c.text(2)); if (l >= physics::kLayers) { c.error = std::format("there is no layer '{}'", c.text(2)); return; } filter.layers = static_cast<u16>(1u << l); }
                std::vector<EntityId> found;
                physics::SimPhysics::overlap(*c.host.scene, ball, pointOf(c, 0), found, filter);
                std::vector<Value> out;
                for (const EntityId e : found) out.emplace_back(e);
                c.result = Value::list(std::move(out)); }, "entitiesIn(point, radius, layer): colliders and characters in a ball" },
            { "traceBall", 3, 4, true, [](C& c) {
                physics::QueryShape ball;
                ball.radius = c.real(2);
                physics::QueryFilter filter;
                filter.ignore = c.self;
                filter.ignoreParts = true;
                physics::RayHit hit{};
                if (physics::SimPhysics::shapecast(*c.host.scene, ball, pointOf(c, 0), c.vec(1), c.real(3, 100.0f), hit, filter))
                    c.result = Value::list({ Value(hit.entity), Value(hit.point), Value(hit.normal), Value(hit.distance) }); }, "traceBall(from, direction, radius, length): like trace, with a ball" },
            { "setJointMotor", 1, 2, true, [](C& c) {
                if (auto* j = get<JointComponent>(c, c.self)) { j->motor = true; j->motorSpeed = c.real(0); if (c.args.size() > 1) j->motorForce = c.real(1); } }, "setJointMotor(speed, force): degrees or metres per second; force 0 lets it run free" },
            { "setJointTarget", 1, 2, true, [](C& c) {
                if (auto* j = get<JointComponent>(c, c.self)) { j->target = c.real(0); if (c.args.size() > 1) j->spring = c.real(1); } }, "setJointTarget(value, hertz): where its spring rests, degrees or metres" },
            { "jointPosition", 0, 0, true, [](C& c) { const auto* j = get<JointComponent>(c, c.self); number(c, j ? j->position : 0.0f); }, "jointPosition(): degrees of a hinge, metres of a slider" },
            { "breakJoint", 0, 0, true, [](C& c) { if (auto* j = get<JointComponent>(c, c.self)) j->broken = true; }, "breakJoint(): its joint lets go" },
            // T25.2
            { "drive", 1, 4, true, [](C& c) {
                if (auto* v = get<VehicleComponent>(c, c.self)) { v->throttle = c.real(0); v->steer = c.real(1); v->brake = c.real(2); v->handBrake = c.real(3); } }, "drive(throttle, steer, brake, handBrake): levers of a vehicle, -1 to 1; they stay" },
            { "setLever", 2, 2, true, [](C& c) {
                auto* v = get<VehicleComponent>(c, c.self);
                const std::string name = c.text(0);
                f32* lever = !v ? nullptr : name == "throttle" ? &v->throttle : name == "brake" ? &v->brake : name == "handBrake" ? &v->handBrake : name == "steer" ? &v->steer : name == "pitch" ? &v->pitch : name == "roll" ? &v->roll : nullptr;
                if (lever) *lever = c.real(1);
                else if (v) c.error = std::format("there is no lever '{}': throttle, brake, handBrake, steer, pitch, roll", name); }, "setLever(name, value): throttle, brake, handBrake, steer, pitch or roll" },
            { "rideIn", 1, 1, true, [](C& c) {
                Scene& s = *c.host.scene;
                const EntityId seat = c.args[0].toEntity();
                auto* cc = get<CharacterControllerComponent>(c, c.self);
                if (!cc) return;
                if (!s.isValid(seat) || seat == c.self || s.isAncestor(c.self, seat)) { c.error = "rideIn needs a seat"; return; }
                s.setParent(c.self, seat);
                auto& tr = s.transform(c.self);
                tr.position = {};
                tr.rotation = {};
                cc->seated  = true; }, "rideIn(part): a character sits there and goes along" },
            { "leaveRide", 1, 1, true, [](C& c) {
                Scene& s = *c.host.scene;
                auto* cc = get<CharacterControllerComponent>(c, c.self);
                if (!cc || !cc->seated) return;
                Quat q = s.transform(c.self).rotation;
                for (EntityId p = s.parentOf(c.self); s.isValid(p); p = s.parentOf(p)) q = s.transform(p).rotation * q;
                const DVec3 to = pointOf(c, 0);
                s.setParent(c.self, ecs::kNullEntity);
                const Vec3 ahead = q.rotate({ 0, 0, 1 });
                auto& tr = s.transform(c.self);
                tr.position = to;
                cc->yaw     = std::atan2(ahead.x, ahead.z);
                tr.rotation = Quat::fromAxisAngle({ 0, 1, 0 }, cc->yaw);
                cc->velocity = {};
                cc->seated  = false; }, "leaveRide(point): a character stands there again" },
            { "isSwimming", 0, 0, true, [](C& c) { const auto* cc = get<CharacterControllerComponent>(c, c.self); c.result = Value(cc && cc->swimming); }, "isSwimming(): a character" },
            { "waterAt", 1, 1, false, [](C& c) {
                const auto& w = c.host.scene->physicsWorld();
                if (!w || !w->water.any()) return;
                if (const WaterPoint p = w->water.sample(pointOf(c, 0)); p.wet) c.result = Value(p.level); }, "waterAt(point): how high the water stands there, nil = no water" },
            // T25.3
            { "splineLength", 1, 1, false, [](C& c) { number(c, splineOf(*c.host.scene, entityOf(c, 0)).length); }, "splineLength(spline): metres" },
            { "splinePoint", 2, 2, false, [](C& c) {
                DVec3 at; Vec3 way, up;
                if (splinePointInWorld(*c.host.scene, entityOf(c, 0), c.real(1), at, way, up)) c.result = Value(at.toFloat()); }, "splinePoint(spline, distance): in the world" },
            { "splineDirection", 2, 2, false, [](C& c) {
                DVec3 at; Vec3 way, up;
                if (splinePointInWorld(*c.host.scene, entityOf(c, 0), c.real(1), at, way, up)) c.result = Value(way); }, "splineDirection(spline, distance): where it goes there" },
            { "splineNearest", 2, 2, false, [](C& c) {
                const EntityId e = entityOf(c, 0);
                const SplineCurve s = splineOf(*c.host.scene, e);
                if (s.parts() == 0) return;
                const TransformComponent& t = c.host.scene->transform(e);
                number(c, s.nearest(t.world.withTranslation({}).inverse().transformVector((pointOf(c, 1) - t.worldPosition).toFloat()))); }, "splineNearest(spline, point or entity): metres along it to the closest place" },
            // ---- levels inside of levels (T25.4) ----
            { "loadLevelPart", 1, 1, false, [](C& c) { if (auto* p = c.host.scene->registry().tryGet<LevelPartComponent>(entityOf(c, 0))) p->wanted = true; }, "loadLevelPart(part): loads a Level Part that is set to Logic; it gets the message partLoaded(part)" },
            { "unloadLevelPart", 1, 1, false, [](C& c) { if (auto* p = c.host.scene->registry().tryGet<LevelPartComponent>(entityOf(c, 0))) p->wanted = false; }, "unloadLevelPart(part): it keeps how it was left" },
            { "levelPartLoaded", 1, 1, false, [](C& c) { const auto* p = c.host.scene->registry().tryGet<LevelPartComponent>(entityOf(c, 0)); c.result = Value(p && p->here); }, "levelPartLoaded(part)" },
            { "raycast", 2, 3, true, [](C& c) {
                physics::RayHit hit{};
                number(c, physics::SimPhysics::raycast(*c.host.scene, c.vec(0), c.vec(1), c.real(2, 100.0f), hit, c.self) ? hit.distance : -1.0); }, "raycast(from, direction, length): metres, -1 = nothing" },
            { "raycastEntity", 2, 3, true, [](C& c) {
                physics::RayHit hit{};
                if (physics::SimPhysics::raycast(*c.host.scene, c.vec(0), c.vec(1), c.real(2, 100.0f), hit, c.self)) c.result = Value(hit.entity); }, "raycastEntity(from, direction, length): what it hits" },

            { "trace", 2, 3, true, [](C& c) {
                physics::RayHit hit{};
                if (physics::SimPhysics::raycast(*c.host.scene, c.vec(0), c.vec(1), c.real(2, 100.0f), hit, c.self, true))
                    c.result = Value::list({ Value(hit.entity), Value(hit.point), Value(hit.normal), Value(hit.distance) }); }, "trace(from, direction, length): [entity, point, normal, distance] or nil; goes through itself and its parts" },
            { "move", 1, 1, true, [](C& c) { if (auto* cc = get<CharacterControllerComponent>(c, c.self)) cc->aiMove = c.vec(0); }, "move(velocity): a character walks like this until told otherwise" },
            { "jump", 0, 0, true, [](C& c) { if (auto* cc = get<CharacterControllerComponent>(c, c.self)) cc->aiJump = true; }, "jump(): a character on the ground" },
            { "dash", 2, 2, true, [](C& c) { if (auto* cc = get<CharacterControllerComponent>(c, c.self)) { cc->dash = c.vec(0); cc->dash.y = 0.0f; cc->dashSeconds = cc->dashLeft = (std::max)(c.real(1), 0.02f); } }, "dash(way, seconds): a character covers this way in this time, fast at first" },
            { "face", 1, 1, true, [](C& c) {
                auto* cc = get<CharacterControllerComponent>(c, c.self);
                if (!cc) return;
                cc->facing = !c.args[0].isNil();
                if (!cc->facing) return;
                const Vec3 to = (pointOf(c, 0) - worldPosition(c, c.self)).toFloat();
                if (to.x * to.x + to.z * to.z > 1e-4f) cc->faceYaw = std::atan2(to.x, to.z); }, "face(point or entity): a character looks there while it walks anywhere; nil = where it goes" },
            { "root", 1, 1, true, [](C& c) { if (auto* cc = get<CharacterControllerComponent>(c, c.self)) cc->rooted = c.args[0].truthy(); }, "root(on): a character does not walk or jump, whatever is pressed" },
            { "isGrounded", 0, 0, true, [](C& c) { const auto* cc = get<CharacterControllerComponent>(c, c.self); c.result = Value(cc && cc->grounded); }, "isGrounded(): a character" },
            { "teleport", 1, 1, true, [](C& c) {
                c.host.scene->transform(c.self).position = pointOf(c, 0);
                if (auto* cc = get<CharacterControllerComponent>(c, c.self)) { cc->velocity = {}; cc->aiMove = {}; cc->ground = ecs::kNullEntity; }
                if (auto* rb = get<RigidBodyComponent>(c, c.self)) { rb->linearVelocity = {}; rb->angularVelocity = {}; rb->sleeping = false; } }, "teleport(point or entity): and stands still" },

            // ---- navigation (T24.1) ----
            { "moveTo", 1, 3, true, [](C& c) {
                const DVec3 goal = c.args.size() >= 3 ? DVec3(c.number(0), c.number(1), c.number(2)) : DVec3(c.vec(0));
                if (auto* nav = activeNavigation(*c.host.scene)) nav->moveTo(*c.host.scene, c.self, goal); }, "moveTo(point or x, y, z): the agent walks there; onArrived or onPathFailed tells how it ended" },
            { "stopMoving", 0, 0, true, [](C& c) { if (auto* nav = activeNavigation(*c.host.scene)) nav->stopMoving(*c.host.scene, c.self); }, "stopMoving(): the agent stands still" },
            { "land", 0, 1, true, [](C& c) {  // T26.6
                auto* nav = activeNavigation(*c.host.scene);
                if (!nav || !get<FlyerComponent>(c, c.self)) return;
                const DVec3 above = c.args.empty() ? worldPosition(c, c.self) : pointOf(c, 0);
                f32 height = -1e9f, h = 0.0f;
                Vec3 normal{ 0, 1, 0 }, n{};
                if (groundFor(*c.host.scene, above, h, n) && h > kNoGround) { height = h; normal = n; }
                physics::RayHit hit{};
                if (physics::SimPhysics::raycast(*c.host.scene, (above + DVec3{ 0, 0.5, 0 }).toFloat(), { 0, -1, 0 }, 300.0f, hit, c.self, true))
                    if (const f32 top = static_cast<f32>(above.y) + 0.5f - hit.distance; top > height) { height = top; normal = hit.normal; }
                if (height > -1e8f && normal.y > 0.7f)
                    c.result = Value(nav->landAt(*c.host.scene, c.self, { above.x, height, above.z })); }, "land(point): one that flies goes down to the ground below there, or below itself; false = no ground to sit on" },
            { "landed", 0, 0, false, [](C& c) { const auto* f = get<FlyerComponent>(c, c.self); c.result = Value(f && f->landed); }, "landed(): it flies, and sits on the ground now" },
            { "isMoving", 0, 0, false, [](C& c) {
                const auto* a = get<NavAgentComponent>(c, c.self);
                c.result = Value(a && a->state == NavAgentState::Moving); }, "isMoving(): the agent is on its way" },
            { "reachable", 1, 3, false, [](C& c) {
                const DVec3 where = c.args.size() >= 3 ? DVec3(c.number(0), c.number(1), c.number(2)) : DVec3(c.vec(0));
                if (auto* nav = activeNavigation(*c.host.scene))
                {
                    DVec3 out{};
                    if (nav->nearestReachable(worldPosition(c, c.self), where, out)) c.result = Value(out.toFloat());
                } }, "reachable(point or x, y, z): the place nearest to it that a path leads to, or nil" },
            { "pathDistance", 0, 0, false, [](C& c) {
                const auto* a = get<NavAgentComponent>(c, c.self);
                c.result = Value(a ? a->pathLeft : 0.0f); }, "pathDistance(): metres left along the path" },

            // ---- senses and minds (T24.2) ----
            { "enemy", 0, 0, true, [](C& c) {
                const auto* s = get<SensesComponent>(c, c.self);
                if (s && c.host.scene->isValid(s->enemy)) c.result = Value(s->enemy); }, "enemy(): whom its senses have noticed, or nil" },
            { "enemyPlace", 0, 0, true, [](C& c) {
                if (const auto* s = get<SensesComponent>(c, c.self)) for (const Perceived& p : s->known) if (p.who == s->enemy && p.noticed) c.result = Value(p.place.toFloat()); }, "enemyPlace(): where it believes the enemy to be, or nil" },
            { "canSee", 1, 1, true, [](C& c) {
                auto* r = runtimeOf(c);
                c.result = Value(r && r->minds && r->minds->canSee(*c.host.scene, c.self, entityOf(c, 0))); }, "canSee(entity): nothing solid is between its eyes and that head" },
            { "sameTeam", 1, 1, true, [](C& c) {
                const EntityId other = entityOf(c, 0);
                c.result = Value(c.host.scene->isValid(other) && mind::MindSystem::sameTeam(*c.host.scene, c.self, other)); }, "sameTeam(entity): both have the same team in Senses or Noticeable" },
            { "noisePlace", 0, 0, true, [](C& c) {
                const auto* s = get<SensesComponent>(c, c.self);
                if (s && s->noiseTime >= 0.0) c.result = Value(s->noise.toFloat()); }, "noisePlace(): where the last noise came from, or nil" },
            { "makeNoise", 1, 2, true, [](C& c) {
                auto* r = runtimeOf(c);
                if (r && r->minds) r->minds->noise(c.args.size() > 1 ? pointOf(c, 1) : worldPosition(c, c.self), c.real(0), c.self); }, "makeNoise(metres, point): how far it can be heard; without a point it comes from here" },
            { "know", 1, 2, true, [](C& c) {
                auto* r = runtimeOf(c);
                if (r && r->minds) r->minds->know(c.self, c.text(0), c.args.size() > 1 ? c.args[1] : Value(true)); }, "know(name, value): for the conditions of its plan; nil = no longer" },
            { "alert", 1, 1, true, [](C& c) {
                auto* r = runtimeOf(c);
                if (r && r->minds) r->minds->alert(*c.host.scene, c.self, entityOf(c, 0), r->time()); }, "alert(entity): its senses notice this one at once, for example because it hit" },
            { "forget", 0, 1, true, [](C& c) {
                auto* r = runtimeOf(c);
                if (r && r->minds) r->minds->forget(*c.host.scene, c.self, entityOf(c, 0)); }, "forget(entity): its senses no longer know it; without one, nobody and no noise" },
            { "circleSpot", 1, 1, true, [](C& c) {
                auto* r = runtimeOf(c);
                c.result = Value((r && r->minds ? r->minds->circleSpot(*c.host.scene, c.self, c.real(0)) : worldPosition(c, c.self)).toFloat()); }, "circleSpot(metres): its place in the circle its group makes around the enemy" },
            { "groupMembers", 0, 0, true, [](C& c) {
                std::vector<Value> all;
                auto* r = runtimeOf(c);
                if (r && r->minds) for (const EntityId e : r->minds->group(*c.host.scene, c.self)) all.emplace_back(e);
                c.result = Value::list(std::move(all)); }, "groupMembers(): the living ones of its group, itself first" },
            { "currentTask", 0, 0, true, [](C& c) {
                auto* r = runtimeOf(c);
                c.result = Value(r && r->minds ? r->minds->task(c.self) : std::string{}); }, "currentTask(): what its plan does now, or \"\"" },

            // ---- places (T26.5) ----
            { "bestPlace", 1, 4, true, [](C& c) {
                auto* r = runtimeOf(c);
                if (!r || !r->minds) return;
                DVec3 given[3]{}, out{};
                const usize n = (std::min)(c.args.size() - 1, usize{ 3 });
                for (usize i = 0; i < n; ++i) given[i] = pointOf(c, i + 1);
                std::string error;
                if (r->minds->places.best(*c.host.scene, c.self, c.text(0), std::span<const DVec3>(given, n), r->time(), out, error)) c.result = Value(out.toFloat());
                else if (!error.empty()) c.error = std::move(error); }, "bestPlace(question, a, b, c): like \"around self 14; hidden enemy; near enemy 8; apart 3\", or nil" },
            { "claimPlace", 1, 2, true, [](C& c) {
                auto* r = runtimeOf(c);
                if (!r || !r->minds) return;
                if (const EntityId e = r->minds->places.claim(*c.host.scene, c.self, c.text(0), c.real(1, 30.0f)); c.host.scene->isValid(e)) c.result = Value(e); }, "claimPlace(what for, metres): takes the nearest free Place To Use for itself, or nil" },
            { "myPlace", 0, 0, true, [](C& c) {
                auto* r = runtimeOf(c);
                if (const EntityId e = r && r->minds ? r->minds->places.claimed(*c.host.scene, c.self) : ecs::kNullEntity; c.host.scene->isValid(e)) c.result = Value(e); }, "myPlace(): the Place To Use it has taken, or nil" },
            { "placeSpot", 1, 1, true, [](C& c) {
                const EntityId e = entityOf(c, 0);
                if (const auto* u = get<UsePlaceComponent>(c, e)) { const auto& t = c.host.scene->transform(e); c.result = Value((t.worldPosition + DVec3(t.world.transformVector(u->at))).toFloat()); } }, "placeSpot(place): where one stands or sits there" },
            { "usePlace", 0, 0, true, [](C& c) {
                auto* r = runtimeOf(c);
                const EntityId e = r && r->minds ? r->minds->places.claimed(*c.host.scene, c.self) : ecs::kNullEntity;
                const auto* u = c.host.scene->isValid(e) ? get<UsePlaceComponent>(c, e) : nullptr;
                if (!u) return;
                const auto& t = c.host.scene->transform(e);
                const Vec3 ahead = t.world.transformVector({ 0, 0, 1 });
                const f32 yaw = std::atan2(ahead.x, ahead.z) + u->turn * kDegToRad;
                auto& mine = c.host.scene->transform(c.self);
                mine.position = t.worldPosition + DVec3(t.world.transformVector(u->at));
                mine.rotation = Quat::fromAxisAngle({ 0, 1, 0 }, yaw);
                if (auto* cc = get<CharacterControllerComponent>(c, c.self)) { cc->velocity = {}; cc->aiMove = {}; cc->yaw = yaw; }
                if (u->clip.isValid()) { PlayOptions o; o.slot = AnimLayer::Stance; o.fadeIn = o.fadeOut = 0.35f; o.stays = true; (void)playLayer(*c.host.scene, *c.host.assets, characterOf(*c.host.scene, c.self), u->clip.id, o); }
                number(c, u->least + (std::max)(u->most - u->least, 0.0f) * static_cast<f32>(random01(c))); }, "usePlace(): goes into the place it has taken and plays its animation; how many seconds to stay" },
            { "leavePlace", 0, 0, true, [](C& c) {
                auto* r = runtimeOf(c);
                if (!r || !r->minds) return;
                if (const EntityId e = r->minds->places.claimed(*c.host.scene, c.self); c.host.scene->isValid(e))
                    if (const auto* u = get<UsePlaceComponent>(c, e); u && u->clip.isValid()) stopLayer(*c.host.scene, characterOf(*c.host.scene, c.self), AnimLayer::Stance, 0.35f);
                r->minds->places.leave(*c.host.scene, c.self); }, "leavePlace(): gives its Place To Use back" },
            { "patrolPlace", 0, 1, true, [](C& c) {
                auto* r = runtimeOf(c);
                DVec3 out{};
                if (r && r->minds && r->minds->places.patrolPlace(*c.host.scene, c.self, !c.args.empty() && c.args[0].truthy(), out)) c.result = Value(out.toFloat()); }, "patrolPlace(next): the point of its Patrol it goes to; true: it was there, the one after it; nil = the end" },
            { "formationPlace", 0, 0, true, [](C& c) {
                auto* r = runtimeOf(c);
                DVec3 out{};
                f32 pace = 0.0f;
                if (r && r->minds && r->minds->places.formationPlace(*c.host.scene, c.self, out, pace)) c.result = Value(out.toFloat()); }, "formationPlace(): its place around the leader of its Formation, or nil" },
            { "hour", 0, 0, false, [](C& c) { number(c, mind::hourNow(*c.host.scene)); }, "hour(): of the day in the Environment, 0 to 24" },

            // ---- the player ----
            { "player", 0, 1, false, [](C& c) {
                const i32 wanted = c.args.empty() ? -1 : static_cast<i32>(c.real(0)) - 1;
                EntityId found = ecs::kNullEntity;
                const i32 here = c.host.scene->localPlayer();  // T25.8: without a number the one at this computer
                c.host.scene->registry().each<CharacterControllerComponent>([&](EntityId e, const CharacterControllerComponent& cc) { if (cc.enablePlayerInput && (wanted < 0 ? found == ecs::kNullEntity || cc.player == here : cc.player == wanted && found == ecs::kNullEntity)) found = e; });
                if (found != ecs::kNullEntity) c.result = Value(found); }, "player(number): the character the player steers, or nil; number: which of up to 4, without: the first there is" },
            { "playerNumber", 0, 1, false, [](C& c) {
                const auto* cc = c.args.empty() ? playerOf(c) : get<CharacterControllerComponent>(c, entityOf(c, 0));
                c.result = Value(cc && cc->enablePlayerInput ? static_cast<f64>(cc->player + 1) : 0.0); }, "playerNumber(entity): 1 to 4, 0 = not steered by a player; without: of itself" },
            { "playerCount", 0, 0, false, [](C& c) {
                u32 n = 0;
                c.host.scene->registry().each<CharacterControllerComponent>([&](EntityId, const CharacterControllerComponent& cc) { n += cc.enablePlayerInput; });
                c.result = Value(static_cast<f64>(n)); }, "playerCount()" },

            // ---- a game on several computers (T25.8) ----
            { "isServer", 0, 0, false, [](C& c) { c.result = Value(!c.host.runtime || !c.host.runtime->net || c.host.runtime->net->isServer()); }, "isServer(): this computer decides; also when somebody plays alone" },
            { "isMine", 0, 0, true, [](C& c) {
                const i32 here = c.host.scene->localPlayer();
                const auto* cc = playerOf(c);
                c.result = Value(cc && cc->enablePlayerInput && (here < 0 || cc->player == here)); }, "isMine(): it is the character of a player at this computer, or belongs to it" },

            { "hostGame", 0, 0, false, [](C& c) { if (auto* g = gameOf(c)) g->requestHost(); }, "hostGame(): the game goes on and others can join it" },
            { "joinGame", 1, 1, false, [](C& c) { if (auto* g = gameOf(c)) g->requestJoin(c.text(0)); }, "joinGame(address): \"192.168.1.5\"; the game here ends when the other one answers" },
            { "leaveGame", 0, 0, false, [](C& c) { if (auto* g = gameOf(c)) g->requestLeave(); }, "leaveGame(): play on alone; at the server: everybody else has to go" },
            { "searchGames", 0, 0, false, [](C& c) { if (auto* g = gameOf(c)) g->searchGames(); }, "searchGames(): asks around in this network, see foundGames()" },
            { "foundGames", 0, 0, false, [](C& c) { if (auto* g = gameOf(c)) c.result = rowsOf(g->foundGames()); }, "foundGames(): a list of [address, name, level, players, most, ping]" },
            { "networkPlayers", 0, 0, false, [](C& c) { if (auto* g = gameOf(c)) c.result = rowsOf(g->networkPlayers()); }, "networkPlayers(): a list of [number, name, ping in ms]; empty when alone" },
            { "networkState", 0, 0, false, [](C& c) { if (auto* g = gameOf(c)) c.result = Value(g->networkState()); }, "networkState(): \"alone\", \"server\", \"asking\", \"loading\" or \"playing\"" },
            { "networkError", 0, 0, false, [](C& c) { if (auto* g = gameOf(c)) c.result = Value(g->networkError()); }, "networkError(): why joining failed or the game ended" },
            { "addOns", 0, 0, false, [](C& c) { if (auto* g = gameOf(c)) c.result = rowsOf(g->addOns()); }, "addOns(): the add-ons that are there, a list of [name, first level] for loadLevel()" },

            // ---- 2D (T25.7) ----
            { "playSprite", 1, 2, true, [](C& c) {
                bool any = false;
                eachBelow(c, [&](EntityId e) {
                    auto* s = get<SpriteComponent>(c, e);
                    if (!s) return;
                    const content::SpriteAsset* a = c.host.assets->sprite(s->sheet.id);
                    if (a && a->sheet && !a->sheet->animation(c.text(0))) return;
                    any = true;
                    const bool again = c.args.size() > 1 && c.args[1].truthy();
                    if (s->animation == c.text(0) && !again && !s->finished) { s->playing = true; return; }
                    s->animation = c.text(0);
                    s->time = 0.0f; s->finished = false; s->playing = true; s->once = s->byMotion;
                });
                c.result = Value(any); }, "playSprite(name, again): an animation of its sprite, or of those below it; again: from the start even if it plays already" },
            { "spriteFinished", 0, 0, true, [](C& c) {
                bool over = false;
                eachBelow(c, [&](EntityId e) { if (const auto* s = get<SpriteComponent>(c, e)) over |= s->finished; });
                c.result = Value(over); }, "spriteFinished(): an animation of its sprite that does not loop has come to its end" },
            { "tileAt", 2, 2, false, [](C& c) {
                const EntityId map = entityOf(c, 0);
                i32 x = 0, y = 0;
                const auto* m = get<TileMapComponent>(c, map);
                c.result = Value(m && tileAt(*c.host.scene, *c.host.assets, map, DVec3(c.args[1].toVec3()), x, y) ? static_cast<f64>(TileGrid::decode(m->tiles).get(x, y)) - 1.0 : -1.0); }, "tileAt(map, place): the number of the tile there, -1 = none" },
            { "setTile", 3, 3, false, [](C& c) {
                const EntityId map = entityOf(c, 0);
                i32 x = 0, y = 0;
                auto* m = get<TileMapComponent>(c, map);
                const content::SpriteAsset* a = m ? c.host.assets->sprite(m->sheet.id) : nullptr;
                if (!a || !a->sheet || !a->look || a->look->columns <= 0 || !tileAt(*c.host.scene, *c.host.assets, map, DVec3(c.args[1].toVec3()), x, y)) { c.result = Value(false); return; }
                TileGrid grid = TileGrid::decode(m->tiles);
                const i32 frame = static_cast<i32>(c.real(2));
                const u16 tile = frame < 0 ? u16{ 0 } : static_cast<u16>(frame + 1);
                if (grid.get(x, y) == tile) { c.result = Value(false); return; }
                // Around a tile of a set of edges the neighbours follow.
                const i32 columns = a->look->columns;
                i32 edges = -1;
                const i32 now = tile ? frame : static_cast<i32>(grid.get(x, y)) - 1;
                for (usize i = 0; i < a->sheet->edges.size() && edges < 0; ++i)
                {
                    const i32 d = now - a->sheet->edges[i].first;
                    if (d >= 0 && d / columns < 4 && now % columns - a->sheet->edges[i].first % columns >= 0 && now % columns - a->sheet->edges[i].first % columns < 4) edges = static_cast<i32>(i);
                }
                paintTile(grid, *a->sheet, columns, x, y, tile, edges);
                m->tiles = grid.encode();
                c.result = Value(true); }, "setTile(map, place, tile): -1 = none; true if something changed" },
            { "isPlayer", 1, 1, false, [](C& c) { const auto* cc = get<CharacterControllerComponent>(c, entityOf(c, 0)); c.result = Value(cc && cc->enablePlayerInput); }, "isPlayer(entity)" },
            { "environment", 0, 0, false, [](C& c) {
                EntityId found = ecs::kNullEntity;
                c.host.scene->registry().each<EnvironmentComponent>([&](EntityId e, const EnvironmentComponent&) { if (found == ecs::kNullEntity) found = e; });
                if (found != ecs::kNullEntity) c.result = Value(found); }, "environment(): sky, fog and weather of the scene, or nil" },
            { "setWeather", 1, 2, false, [](C& c) {  // T26.1
                static constexpr const char* kStates[]{ "Clear", "Cloudy", "Overcast", "Rain", "Storm" };
                EnvironmentComponent* env = nullptr;
                c.host.scene->registry().each<EnvironmentComponent>([&](EntityId, EnvironmentComponent& e) { env = &e; });
                if (!env) { c.error = "the scene has no Environment"; return; }
                const u64 kind = weatherOf(c, 0);
                i32 state = -1;
                if (kind == 0) for (i32 i = 0; i < 5; ++i) if (c.text(0) == kStates[i]) state = i;
                if (kind == 0 && state < 0) { c.error = "there is no weather '" + c.text(0) + "'"; return; }
                env->weatherEnabled = true;
                env->weatherKind.id = kind;
                if (state >= 0) env->weatherState = static_cast<WeatherState>(state);
                if (c.args.size() > 1) env->weatherTransitionSeconds = std::clamp(c.real(1, 15.0f), 0.25f, 3600.0f);
                c.host.scene->registry().each<WeatherCycleComponent>([](EntityId, WeatherCycleComponent& w) { w.enabled = false; }); },
                "setWeather(kind, seconds): a kind of weather by name (\"Blizzard\") or as an asset, within so many seconds; a Weather Cycle stops" },
            { "weather", 0, 1, false, [](C& c) {
                static constexpr const char* kStates[]{ "Clear", "Cloudy", "Overcast", "Rain", "Storm" };
                const WeatherNow& w = c.host.scene->weatherNow();
                if (c.args.empty())
                {
                    if (!w.active) return;
                    c.result = Value(w.kind != 0 ? c.host.assets->nameOf(w.kind) : std::string(kStates[std::clamp(w.state, 0, 4)]));
                    return;
                }
                if (const std::optional<f32> v = w.number(c.text(0))) c.result = Value(static_cast<f64>(w.active ? *v : 0.0f));
                else c.error = "weather() knows rain, flakes, wind, fog, clouds, wetness, snowCover, dustCover, aurora, share"; },
                "weather(): the name of the weather it is or goes to, or nil; weather(\"rain\"), \"flakes\", \"wind\" (m/s), \"snowCover\", \"wetness\", \"fog\", \"clouds\", \"aurora\": how much of it there is" },
            { "strikeLightning", 1, 2, false, [](C& c) {
                WeatherStrike s;
                s.foot = c.args[0].toVec3();
                s.top = 1200.0f;
                s.bolt = true;
                s.seed = static_cast<u32>(random01(c) * 1.0e9) | 1u;
                s.strokes = 3;
                s.at = { 0.0f, 0.09f, 0.21f, 0.0f };
                s.power = { 1.0f, 0.7f, 0.5f, 0.0f };
                s.distance = 0.0f;  // measured from the camera
                if (c.host.scene->weatherNow().strikes.size() < 32) c.host.scene->weatherNow().strikes.push_back(s); },
                "strikeLightning(place): a bolt goes down there now, with light and thunder" },
            { "markOnMap", 1, 4, true, [](C& c) {
                const EntityId e = c.args[0].toEntity();
                if (!c.host.scene->isValid(e)) return;
                ecs::Registry& reg = c.host.scene->registry();
                auto* m = reg.tryGet<MapMarkComponent>(e);
                if (!m) m = &reg.emplace<MapMarkComponent>(e);
                m->shown = c.args.size() < 2 || c.args[1].truthy();
                if (c.args.size() > 2 && !c.args[2].isNil()) m->label = c.text(2);
                if (c.args.size() > 3 && !c.args[3].isNil()) m->kind = c.text(3); },
                "markOnMap(entity, shown, label, kind): a mark on the map, or no longer; the label and the kind only when they change" },
            { "revealMap", 1, 2, false, [](C& c) { (void)world::uncoverMap(*c.host.scene, DVec3(c.args[0].toVec3()), c.real(1, 0.0f)); },
                "revealMap(place, radius): that part of the map is known from now on; without a radius as far as a player sees" },
            { "mapSeen", 0, 1, false, [](C& c) {
                const auto* t = c.args.empty() ? get<TransformComponent>(c, c.self) : nullptr;
                const DVec3 at = c.args.empty() ? (t ? t->worldPosition : DVec3{}) : DVec3(c.args[0].toVec3());
                const EntityId map = world::mapAt(*c.host.scene, at);
                if (const auto* m = c.host.scene->isValid(map) ? c.host.scene->registry().tryGet<WorldMapComponent>(map) : nullptr) c.result = Value(static_cast<f64>(world::mapShareSeen(*m))); },
                "mapSeen(place): how much of the map there the players know, 0 to 1; nil: there is no map" },
            { "keyDown", 1, 1, false, [](C& c) { c.result = Value(inputOf(c) && inputOf(c)->named(c.text(0), false)); }, "keyDown(name): an action like \"Interact\", a key, \"MouseLeft\" or \"PadX\"; several with | between them" },
            { "keyPressed", 1, 1, false, [](C& c) { c.result = Value(inputOf(c) && inputOf(c)->named(c.text(0), true)); }, "keyPressed(name): in this frame" },
            { "stick", 1, 1, false, [](C& c) {
                const platform::InputState* in = inputOf(c);
                if (!in) { c.result = Value(Vec3{}); return; }
                const platform::Gamepad& p = in->pad;
                c.result = Value(c.text(0) == "right" ? Vec3{ p.rightX, 0.0f, p.rightY } : Vec3{ p.leftX, 0.0f, p.leftY }); }, "stick(\"left\" or \"right\"): x and z from -1 to 1" },
            { "axis", 1, 1, false, [](C& c) {
                const platform::InputState* in = inputOf(c);
                const Vec2 v = in ? in->actions().value(*in, c.text(0)) : Vec2{};
                c.result = Value(Vec3{ v.x, 0.0f, v.y }); }, "axis(action): of a stick action like \"Move\", x and z from -1 to 1" },
            { "actionLabel", 1, 2, false, [](C& c) {
                static const platform::InputState kNone{};
                const platform::InputState& in = inputOf(c) ? *inputOf(c) : kNone;
                c.result = Value(in.actions().prompt(c.text(0), c.args.size() > 1 ? c.args[1].truthy() : in.usingPad)); }, "actionLabel(action, of the pad): the key that does it, to show; without the second: of what the player uses" },
            { "wishDirection", 0, 0, false, [](C& c) { c.result = Value(wishDirection(c)); }, "wishDirection(): where the player steers to, in the world; nothing pressed = (0, 0, 0)" },
            { "lockCamera", 1, 1, true, [](C& c) { if (auto* h = get<HeroComponent>(c, c.self)) h->run.lock = c.args[0].toEntity(); }, "lockCamera(entity): its camera keeps this in view; nil = free" },
            { "addCameraShake", 0, 1, false, [](C& c) { world::triggerSceneCameraShake(*c.host.scene, c.real(0, 0.5f)); }, "addCameraShake(strength)" },
            { "vibrate", 2, 4, false, [](C& c) {
                world::Vibration v{ .low = c.real(0, 0.5f), .high = c.real(1, 0.5f), .seconds = c.real(2, 0.25f), .radius = c.real(3, 0.0f) };
                if (v.radius <= 0.0f) v.of = c.self;
                else if (c.host.scene->isValid(c.self)) v.at = c.host.scene->transform(c.self).worldPosition;
                world::vibrate(*c.host.scene, v); }, "vibrate(low, high, seconds, radius): gamepads: the heavy and the light motor, 0 to 1. With a radius (m) those near this entity feel it, weaker with the way; without, the player that this is, or everybody" },
            { "setTimeScale", 0, 1, false, [](C& c) { c.host.scene->setTimeScale(c.real(0, 1.0f)); }, "setTimeScale(x): 1 = normal" },

            // ---- the game (T21.7): facts, saves, levels. What changes the level happens after this frame. ----
            { "setFact", 2, 2, false, [](C& c) { if (auto* r = runtimeOf(c)) r->facts.set(c.text(0), factOf(c, 1)); }, "setFact(name, value): what the game remembers, in every level and in saves; names that begin with \"temp.\" are not saved" },
            { "addFact", 1, 2, false, [](C& c) { if (auto* r = runtimeOf(c)) number(c, r->facts.add(c.text(0), c.number(1, 1.0))); }, "addFact(name, by): counts; the new value" },
            { "fact", 1, 2, false, [](C& c) {
                auto* r = runtimeOf(c);
                if (!r) return;
                if (const game::FactValue* v = r->facts.find(c.text(0))) c.result = std::visit([](const auto& x) { return Value(x); }, *v);
                else if (c.args.size() > 1) c.result = c.args[1]; }, "fact(name, otherwise): nil or the second when nobody has set it" },
            { "hasFact", 1, 1, false, [](C& c) { if (auto* r = runtimeOf(c)) c.result = Value(r->facts.find(c.text(0)) != nullptr); }, "hasFact(name)" },
            { "watchFact", 1, 1, false, [](C& c) { if (auto* r = runtimeOf(c)) r->watchFacts(c.text(0), c.self); }, "watchFact(name): from now on this entity gets factChanged(name, value); \"quest.*\" = all that begin like this" },
            { "listen", 1, 1, false, [](C& c) { if (auto* r = runtimeOf(c)) r->hear(r->declareMessage(c.text(0)), c.self); }, "listen(message): from now on this entity gets every message of this name, whoever it is for" },
            { "saveGame", 1, 2, false, [](C& c) { if (auto* g = gameOf(c)) g->requestSave(c.text(0), c.args.size() > 1 ? c.text(1) : std::string(), c.self); }, "saveGame(name, note): after this frame; then this entity gets gameSaved(name, worked)" },
            { "loadGame", 1, 1, false, [](C& c) { if (auto* g = gameOf(c)) g->requestLoad(c.text(0)); }, "loadGame(name): after this frame" },
            { "hasSave", 1, 1, false, [](C& c) { if (auto* g = gameOf(c)) c.result = Value(g->hasSave(c.text(0))); }, "hasSave(name)" },
            { "loadLevel", 1, 1, false, [](C& c) { if (auto* g = gameOf(c)) g->requestLevel(c.text(0)); }, "loadLevel(path): after this frame; a level that was visited is as it was left" },
            { "restartLevel", 0, 0, false, [](C& c) { if (auto* g = gameOf(c)) g->requestRestart(); }, "restartLevel(): this level as it was made; the facts stay" },
            { "currentLevel", 0, 0, false, [](C& c) { if (auto* g = gameOf(c)) c.result = Value(g->level()); }, "currentLevel(): its path" },
            { "quitGame", 0, 0, false, [](C& c) { if (auto* g = gameOf(c)) g->requestQuit(); }, "quitGame(): after this frame, when a save on its way is written" },

            // ---- interfaces (T24.4): files of Content/Interface, made in the Interface tab ----
            { "translated", 1, 1, false, [](C& c) { c.result = Value(game::tr(c.text(0))); }, "translated(text): in the language of the player; what widgets show is translated without it" },
            { "language", 0, 0, false, [](C& c) { c.result = Value(game::texts().code()); }, "language(): of the player, like \"en\"" },
            { "setLanguage", 1, 1, false, [](C& c) { if (auto* g = gameOf(c)) g->setLanguage(c.text(0)); }, "setLanguage(code): \"de\", if there is a file for it in Content/Languages" },
            { "subtitle", 1, 3, false, [](C& c) { if (auto* g = gameOf(c)) g->subtitle(c.text(0), c.real(1, 0.0f), c.text(2)); }, "subtitle(text, seconds, speaker): at the lower edge; 0 seconds: as long as it takes to read. Sounds bring their own" },
            { "playFilm", 1, 2, false, [](C& c) { if (auto* g = gameOf(c)) c.result = Value(g->playFilm(c.text(0), c.args.size() < 2 || c.args[1].truthy())); }, "playFilm(path, canSkip): over the whole screen; the game stands still until it is over, so the line behind a wait(0) comes after it. Several: one after the other" },
            { "stopFilm", 0, 0, false, [](C& c) { if (auto* g = gameOf(c)) g->stopFilm(); }, "stopFilm(): the one over the whole screen, and those that wait behind it" },
            { "filmPlaying", 0, 1, false, [](C& c) { if (auto* g = gameOf(c)) c.result = Value(g->filmPlaying(c.args.empty() ? ecs::kNullEntity : entityOf(c, 0))); }, "filmPlaying(screen): whether the film of this Screen has not ended; without one: whether a film is over the whole screen" },
            { "showUi", 1, 1, false, [](C& c) { if (auto* g = gameOf(c)) c.result = Value(g->showScreen(c.text(0))); }, "showUi(name): opens Content/Interface/name.achui; false when there is none" },
            { "hideUi", 0, 1, false, [](C& c) { if (auto* g = gameOf(c)) g->hideScreen(c.args.empty() ? std::string() : c.text(0)); }, "hideUi(name): without a name the highest one that takes the input" },
            { "isUiOpen", 1, 1, false, [](C& c) { if (auto* g = gameOf(c)) c.result = Value(g->isScreenOpen(c.text(0))); }, "isUiOpen(name)" },
            { "playUi", 2, 2, false, [](C& c) { if (auto* g = gameOf(c)) c.result = Value(g->playScreen(c.text(0), c.text(1))); }, "playUi(name, animation): one of the animations of an open interface" },
            { "setUiValue", 3, 3, false, [](C& c) { if (auto* g = gameOf(c)) { game::FactValue v = factOf(c, 2); c.result = Value(g->setScreenValue(c.text(0), c.text(1), std::move(v))); } }, "setUiValue(name, parameter, value): what an open interface reads as param.parameter" },
            { "setUiList", 3, 3, false, [](C& c) {
                auto* g = gameOf(c);
                if (!g) return;
                const auto isList = [](const Value& v) { return v.kind() == ValueKind::List; };
                if (!isList(c.args[1]) || !isList(c.args[2])) { c.error = "setUiList(list, [\"name\", \"price\"], [[\"Sword\", 10], [\"Bow\", 20]])"; return; }
                const std::vector<Value>& names = c.args[1].items();
                std::vector<game::GameServices::ScreenRow> rows;
                for (const Value& line : c.args[2].items())
                {
                    game::GameServices::ScreenRow& row = rows.emplace_back();
                    for (usize i = 0; i < names.size(); ++i)
                    {
                        const Value v = isList(line) ? (i < line.items().size() ? line.items()[i] : Value{}) : (i == 0 ? line : Value{});
                        if (v.isNil()) continue;
                        row.push_back({ names[i].toString(), v.kind() == ValueKind::Bool ? game::FactValue(v.boolean()) : v.isNumber() ? game::FactValue(v.number()) : game::FactValue(v.toString()) });
                    }
                }
                g->setScreenList(c.text(0), std::move(rows)); }, "setUiList(list, names, rows): what the list widgets of this name show; a row reads row.name" },

            // ---- stories (T24.3): quests, conversations, cutscenes ----
            { "beginQuest", 1, 1, false, [](C& c) { if (auto* s = storyOf(c)) c.result = Value(s->beginQuest(c.text(0))); }, "beginQuest(name): Content/Stories/name.achquest; false when it has begun already" },
            { "setQuest", 2, 2, false, [](C& c) { if (auto* s = storyOf(c)) c.result = Value(s->setQuest(c.text(0), c.text(1))); }, "setQuest(name, stage): goes on there; also \"done\" and \"failed\"" },
            { "questStage", 1, 1, false, [](C& c) {
                auto* r = runtimeOf(c);
                if (const game::FactValue* v = r ? r->facts.find("quest." + c.text(0)) : nullptr) c.result = Value(game::factToString(*v)); }, "questStage(name): where it is, \"done\" and \"failed\" at its end; nil = not begun" },
            { "playCutscene", 1, 1, false, [](C& c) { if (auto* s = storyOf(c)) c.result = Value(s->playCutscene(c.text(0), c.self)); }, "playCutscene(name): Content/Stories/name.achcut; then this entity gets cutsceneOver(name, skipped)" },
            { "stopCutscene", 0, 0, false, [](C& c) { if (auto* s = storyOf(c)) s->stopCutscene(); }, "stopCutscene(): everything is where it would be at its end" },
            { "isCutscene", 0, 0, false, [](C& c) { if (auto* s = storyOf(c)) c.result = Value(s->inCutscene()); }, "isCutscene(): one plays" },
            { "isTalking", 0, 1, false, [](C& c) {
                if (auto* s = storyOf(c)) c.result = Value(s->talk().active && (c.args.empty() || c.args[0].isNil() || s->talk().asker == entityOf(c, 0))); }, "isTalking(entity): somebody talks with the player; with an entity, in its script" },
            { "lineOver", 2, 4, false, [](C& c) {
                auto* s = storyOf(c);
                if (!s) return;
                const u64 voice = c.args.size() < 3 || c.args[2].isNil() ? 0 : (c.args[2].kind() == ValueKind::Asset ? c.args[2].assetId() : c.host.assets->resolve(c.text(2), reflect::AssetKind::Audio));
                c.result = Value(s->lineOver(c.self, c.args[0], c.text(1), voice, c.real(3))); }, "lineOver(speaker, text, voice, seconds): what 'say' waits for; ask in every frame" },
            { "answerOf", 3, 4, false, [](C& c) {
                auto* s = storyOf(c);
                if (!s) return;
                if (c.args[2].kind() != ValueKind::List) { c.error = "the answers have to be a list"; return; }
                std::vector<std::string> answers;
                for (const Value& v : c.args[2].items()) answers.push_back(v.toString());
                std::array<bool, 64> open{};
                if (answers.size() > open.size()) { c.error = "that is too many answers"; return; }
                const bool some = c.args.size() > 3 && c.args[3].kind() == ValueKind::List;
                for (usize i = 0; i < answers.size(); ++i) open[i] = !some || i >= c.args[3].items().size() || c.args[3].items()[i].truthy();
                const i32 a = s->answerOf(c.self, c.args[0], c.args[1].isNil() ? std::string() : c.text(1), answers, { open.data(), answers.size() });
                if (a != story::StorySystem::kNoAnswerYet) number(c, a); }, "answerOf(speaker, question, answers, open): what 'choice' waits for: nil, then the number of the answer; -1 = none is open" },

            // ---- dynamic bones (T23.1): of the entity and all its parts ----
            { "setDynamicBoneStrength", 2, 2, true, [](C& c) { eachBelow(c, [&](EntityId e) { if (auto* d = get<DynamicBonesComponent>(c, e)) (void)anim::setDynamicBoneGroupStrength(*d, c.text(0), c.real(1)); }); }, "setDynamicBoneStrength(group, strength): 0 = as animated, 1 = free" },
            { "getDynamicBoneStrength", 1, 1, true, [](C& c) { f64 v = 0.0; eachBelow(c, [&](EntityId e) { if (const auto* d = get<DynamicBonesComponent>(c, e)) v = (std::max)(v, static_cast<f64>(anim::getDynamicBoneGroupStrength(*d, c.text(0)))); }); number(c, v); }, "getDynamicBoneStrength(group)" },
            { "setDynamicBoneWind", 2, 2, true, [](C& c) { eachBelow(c, [&](EntityId e) { if (auto* d = get<DynamicBonesComponent>(c, e)) (void)anim::setDynamicBoneGroupWind(*d, c.text(0), c.real(1)); }); }, "setDynamicBoneWind(group, scale): 1 = the wind as it is" },
            { "getDynamicBoneWind", 1, 1, true, [](C& c) { f64 v = 0.0; eachBelow(c, [&](EntityId e) { if (const auto* d = get<DynamicBonesComponent>(c, e)) v = (std::max)(v, static_cast<f64>(anim::getDynamicBoneGroupWind(*d, c.text(0)))); }); number(c, v); }, "getDynamicBoneWind(group)" },
            // ---- fighting (T21.6) ----
            { "playAction", 1, 5, true, [](C& c) {
                world::PlayOptions o;
                const std::string bone = c.text(2);
                o.rate   = c.real(1, 1.0f);
                o.bone   = c.args.size() > 2 && !c.args[2].isNil() ? std::string_view(bone) : std::string_view{};
                o.fadeIn = c.real(3, 0.10f);
                o.stays  = c.args.size() > 4 && c.args[4].truthy();
                number(c, playLayer(*c.host.scene, *c.host.assets, characterOf(*c.host.scene, c.self), clipOf(c, 0), o)); }, "playAction(clip, rate, from bone, fade in, stays): on top of the pose, on this bone and all below it; its number, 0 = no such clip" },
            { "setStance", 1, 3, true, [](C& c) {
                const EntityId who = characterOf(*c.host.scene, c.self);
                if (c.args[0].isNil()) { stopLayer(*c.host.scene, who, AnimLayer::Stance, c.real(2, 0.25f)); return; }
                world::PlayOptions o;
                const std::string bone = c.text(1);
                o.slot   = AnimLayer::Stance;
                o.bone   = c.args.size() > 1 && !c.args[1].isNil() ? std::string_view(bone) : std::string_view{};
                o.fadeIn = o.fadeOut = c.real(2, 0.25f);
                (void)playLayer(*c.host.scene, *c.host.assets, who, clipOf(c, 0), o); }, "setStance(clip, from bone, fade): how it holds itself below all actions; nil = none" },
            { "stopAction", 0, 1, true, [](C& c) { stopLayer(*c.host.scene, characterOf(*c.host.scene, c.self), AnimLayer::Action, c.real(0, 0.18f)); }, "stopAction(fade out)" },
            { "actionTime", 0, 0, true, [](C& c) { const AnimLayer* l = playingLayer(*c.host.scene, characterOf(*c.host.scene, c.self), AnimLayer::Action); number(c, l ? l->time : -1.0); }, "actionTime(): seconds into the action, -1 = none plays" },
            // ---- animation runtime one-shots & curves (T22.1) ----
            { "playOneShot", 1, 5, true, [](C& c) {
                anim::OneShotOptions o;
                const std::string mask = c.args.size() > 1 && !c.args[1].isNil() ? c.text(1) : std::string{};
                o.mask    = mask;
                o.fadeIn  = c.real(2, 0.10f);
                o.fadeOut = c.real(3, 0.18f);
                o.rate    = c.real(4, 1.0f);
                number(c, anim::playOneShot(*c.host.scene, *c.host.assets, c.self, clipOf(c, 0), o)); }, "playOneShot(clip, mask, fade in, fade out, rate): plays a one-shot action over the running graph; 0 = no such clip" },
            { "stopOneShot", 0, 1, true, [](C& c) { anim::stopOneShot(*c.host.scene, c.self, c.real(0, 0.18f)); }, "stopOneShot(fade out): fades out the active one-shot action" },
            { "isOneShotPlaying", 0, 0, true, [](C& c) { c.result = Value(anim::isOneShotPlaying(*c.host.scene, c.self)); }, "isOneShotPlaying(): true while a one-shot action is playing" },
            { "oneShotPart", 0, 0, true, [](C& c) { c.result = Value(anim::oneShotPart(*c.host.scene, c.self)); }, "oneShotPart(): bone mask or part name of the active one-shot, empty if none" },
            { "animCurve", 1, 2, true, [](C& c) { number(c, anim::getAnimCurveValue(*c.host.scene, c.self, c.text(0), c.real(1, 0.0f))); }, "animCurve(name, fallback): current sampled value of a named animation float curve" },
            // ---- animation graph parameters & state (T22.4) ----
            { "animParam", 1, 1, true, [](C& c) {
                number(c, static_cast<f64>(anim::findEntityAnimParam(*c.host.scene, *c.host.assets, c.self, c.text(0)))); }, "animParam(name): resolves a parameter name once into an integer handle (-1 if not found) for fast setAnimParam/getAnimParam" },
            { "setAnimParam", 2, 2, true, [](C& c) {
                const f32 val = c.args[1].kind() == ValueKind::Bool ? (c.args[1].boolean() ? 1.0f : 0.0f) : c.real(1);
                if (c.args[0].kind() == ValueKind::Number)
                    anim::setEntityAnimParamByIndex(*c.host.scene, *c.host.assets, c.self, static_cast<i32>(c.args[0].number()), val);
                else
                    anim::setEntityAnimParam(*c.host.scene, *c.host.assets, c.self, c.text(0), val); }, "setAnimParam(handleOrName, value): sets a parameter on the character's animation graph (prefer integer handle from animParam)" },
            { "setAnimTrigger", 1, 1, true, [](C& c) {
                if (c.args[0].kind() == ValueKind::Number)
                    anim::setEntityAnimParamByIndex(*c.host.scene, *c.host.assets, c.self, static_cast<i32>(c.args[0].number()), 1.0f);
                else
                    anim::setEntityAnimTrigger(*c.host.scene, *c.host.assets, c.self, c.text(0)); }, "setAnimTrigger(handleOrName): fires a Trigger parameter on the character's animation graph" },
            { "getAnimParam", 1, 2, true, [](C& c) {
                const f32 def = c.real(1, 0.0f);
                if (c.args[0].kind() == ValueKind::Number)
                    number(c, anim::getEntityAnimParamByIndex(*c.host.scene, c.self, static_cast<i32>(c.args[0].number()), def));
                else
                    number(c, anim::getEntityAnimParam(*c.host.scene, c.self, c.text(0), def)); }, "getAnimParam(handleOrName, fallback): reads a parameter from the character's animation graph" },
            { "animState", 0, 1, true, [](C& c) { c.result = Value(anim::getEntityAnimState(*c.host.scene, c.self, c.args.size() > 0 ? c.text(0) : std::string{})); }, "animState(layer): current active state name of the character's animation graph" },
            { "hitStop", 1, 1, true, [](C& c) { holdStill(*c.host.scene, characterOf(*c.host.scene, c.self), (std::min)(c.real(0), 1.0f)); }, "hitStop(seconds): this character stands still for a moment" },
            { "jolt", 3, 3, true, [](C& c) { joltBone(*c.host.scene, *c.host.assets, characterOf(*c.host.scene, c.self), c.text(0), c.vec(1), c.real(2)); }, "jolt(bone, direction, degrees): the body gives way to a blow and springs back" },
            { "pushBody", 2, 2, true, [](C& c) { c.result = Value(anim::pushBody(*c.host.scene, characterOf(*c.host.scene, c.self), c.vec(0), c.host.scene->isValid(entityOf(c, 1)) ? worldPosition(c, entityOf(c, 1)) : DVec3(c.vec(1)))); }, "pushBody(impulse in N s, point): a blow against the body, which gives way and comes back to its animation; 40 is a hard one. False = this needs a Ragdoll component" },
            { "fallDown", 0, 1, true, [](C& c) { c.result = Value(anim::fallDown(*c.host.scene, characterOf(*c.host.scene, c.self), c.args.empty() || c.args[0].isNil() ? Vec3{} : c.vec(0))); }, "fallDown(impulse in N s): the body falls as things fall. Sends cameToRest(). False = this needs a Ragdoll component" },
            { "standUp", 0, 0, true, [](C& c) { c.result = Value(anim::standUp(*c.host.scene, characterOf(*c.host.scene, c.self))); }, "standUp(): from where it lies; sends stoodUp(). False = it is not down" },
            { "isDown", 0, 0, true, [](C& c) { c.result = Value(anim::isDown(*c.host.scene, characterOf(*c.host.scene, c.self))); }, "isDown(): it falls, lies or stands up" },
            { "attribute", 1, 2, true, [](C& c) { auto* a = attributesOf(*c.host.scene, c.self); number(c, a ? attributeValue(*a, c.text(0), c.real(1)) : c.number(1)); }, "attribute(name, otherwise): with its effects" },
            { "attributeMost", 1, 1, true, [](C& c) { auto* a = attributesOf(*c.host.scene, c.self); number(c, a ? attributeMost(*a, c.text(0)) : 0.0); }, "attributeMost(name): its upper end" },
            { "changeAttribute", 2, 2, true, [](C& c) { auto* a = attributesOf(*c.host.scene, c.self); number(c, a ? changeAttribute(*a, c.text(0), c.real(1)) : 0.0); }, "changeAttribute(name, by): how much of it was possible" },
            { "addEffect", 2, 6, true, [](C& c) {
                auto* a = attributesOf(*c.host.scene, c.self);
                if (!a) { c.error = "this needs an Attributes component"; return; }
                addEffect(*a, { c.text(0), c.args.size() > 2 ? c.text(2) : std::string{}, c.real(1), c.real(3), c.real(4), c.real(5, 1.0f) }); }, "addEffect(name, seconds, attribute, per second, add, multiply): seconds below 0 = until removed; without an attribute it is only a mark" },
            { "removeEffect", 1, 1, true, [](C& c) { auto* a = attributesOf(*c.host.scene, c.self); c.result = Value(a && removeEffect(*a, c.text(0))); }, "removeEffect(name)" },
            { "hasEffect", 1, 1, true, [](C& c) { const auto* a = attributesOf(*c.host.scene, c.self); c.result = Value(a && findEffect(*a, c.text(0))); }, "hasEffect(name)" },

            // ---- sound, animation, effects ----
            { "playSound", 1, 4, true, [](C& c) {
                if (!c.host.audio) return;
                audio::SoundCall s;
                s.sound = soundOf(c, 0); s.entity = c.self; s.at = worldPosition(c, c.self).toFloat(); s.volume = c.real(1, c.host.assets->sound(s.sound) ? 1.0f : 0.8f);
                if (c.args.size() > 3) s.words = { { c.text(2), c.text(3) } };
                number(c, static_cast<f64>(c.host.audio->play(*c.host.assets, s))); }, "playSound(asset, volume, word, value): a sound, its name or a file; goes with this entity; the word is for its cases, like \"ground\", \"Wood\". Gives a number for stopSound" },
            { "playSoundAt", 2, 3, false, [](C& c) {
                if (!c.host.audio) return;
                audio::SoundCall s;
                s.sound = soundOf(c, 0); s.at = c.vec(1); s.volume = c.real(2, 1.0f);
                number(c, static_cast<f64>(c.host.audio->play(*c.host.assets, s))); }, "playSoundAt(asset, point, volume)" },
            { "stopSound", 1, 2, false, [](C& c) { if (c.host.audio) c.host.audio->stop(static_cast<u64>((std::max)(c.number(0), 0.0)), c.real(1, -1.0f)); }, "stopSound(playing, seconds): what playSound gave; it fades out" },
            { "soundPlaying", 1, 1, false, [](C& c) { c.result = Value(c.host.audio && c.host.audio->isPlaying(static_cast<u64>((std::max)(c.number(0), 0.0)))); }, "soundPlaying(playing): is it still heard?" },
            { "setSoundValue", 3, 3, false, [](C& c) {
                if (c.args[0].kind() != ValueKind::Entity) { if (c.host.audio) c.host.audio->setNumber(static_cast<u64>((std::max)(c.number(0), 0.0)), c.text(1), c.real(2)); return; }
                auto* a = get<AudioSourceComponent>(c, entityOf(c, 0));
                if (!a) return;
                const std::string name = c.text(1);
                for (auto& [n, v] : a->numbers) if (n == name) { v = c.real(2); return; }
                a->numbers.emplace_back(name, c.real(2)); }, "setSoundValue(playing or entity, name, number): for the curves of a sound, or of the Audio Source of an entity" },
            { "playMusic", 1, 2, false, [](C& c) { if (c.host.audio) c.host.audio->playMusic(*c.host.assets, soundOf(c, 0), c.text(1)); }, "playMusic(music, state): without a state its conditions choose" },
            { "setMusic", 1, 1, false, [](C& c) { if (c.host.audio) c.host.audio->setMusicState(*c.host.assets, c.text(0)); }, "setMusic(state): changes in time with the music" },
            { "stopMusic", 0, 1, false, [](C& c) { if (c.host.audio) c.host.audio->stopMusic(c.real(0, 2.0f)); }, "stopMusic(seconds)" },
            { "musicState", 0, 0, false, [](C& c) { c.result = Value(c.host.audio ? c.host.audio->musicState() : std::string{}); }, "musicState(): the state that plays, or \"\"" },
            { "mixSnapshot", 2, 3, false, [](C& c) { if (c.host.audio) c.host.audio->setSnapshot(c.text(0), c.args[1].truthy(), c.real(2, -1.0f)); }, "mixSnapshot(name, on, seconds): one of the mixer" },
            { "setBusVolume", 2, 2, false, [](C& c) { if (c.host.audio) c.host.audio->setBusVolume(c.text(0), c.real(1)); }, "setBusVolume(bus, 0 to 1): what the player wants, for a settings menu" },
            { "busVolume", 1, 1, false, [](C& c) { number(c, c.host.audio ? c.host.audio->busVolume(c.text(0)) : 1.0); }, "busVolume(bus)" },
            { "materialOf", 1, 1, false, [](C& c) { c.result = Value(audio::materialOf(*c.host.scene, entityOf(c, 0))); }, "materialOf(entity): its physics material, like \"Wood\"" },
            { "setAnimSpeed", 1, 1, true, [](C& c) { if (auto* s = get<SkinnedMeshComponent>(c, c.self)) s->speedParam = c.real(0); }, "setAnimSpeed(x)" },
            { "setAnimWave", 1, 1, true, [](C& c) { if (auto* s = get<SkinnedMeshComponent>(c, c.self)) s->waveParam = c.real(0); }, "setAnimWave(x)" },
            { "setMorph", 2, 2, true, [](C& c) { morph(c, true); }, "setMorph(name, weight)" },
            { "getMorph", 1, 1, true, [](C& c) { morph(c, false); }, "getMorph(name)" },
            { "lookAt", 1, 2, true, [](C& c) {
                eachBelow(c, [&](EntityId e) {
                    auto* s = get<SkinnedMeshComponent>(c, e);
                    if (!s) return;
                    const f32 weight = c.real(1, 1.0f);
                    s->lookAtEnabled = weight > 0.0f;
                    s->lookAtWeight  = weight;
                    s->lookAtTarget  = c.host.scene->transform(e).world.inverse().transformPoint(pointOf(c, 0).toFloat()); }); }, "lookAt(point, weight): eyes and head" },
            // ---- T26.7 ----
            { "speak", 1, 2, true, [](C& c) {
                if (!c.host.audio) return;
                audio::SoundCall s;
                s.sound = soundOf(c, 0); s.entity = c.self; s.at = worldPosition(c, c.self).toFloat(); s.volume = 1.0f; s.voice = true;
                if (c.args.size() > 1 && c.args[1].kind() == ValueKind::Entity) s.to = c.args[1].toEntity();
                number(c, static_cast<f64>(c.host.audio->play(*c.host.assets, s))); }, "speak(sound, to): this entity says it, its Face moves and looks at whom it speaks to; returns what stopSound() wants" },
            { "setMood", 1, 3, true, [](C& c) {
                static constexpr std::string_view kMoods[] = { "neutral", "happy", "sad", "angry", "afraid", "surprised", "disgusted" };
                auto* f = anim::faceOf(*c.host.scene, c.args.size() > 2 ? entityOf(c, 2) : c.self);
                const auto it = std::ranges::find(kMoods, std::string_view(c.text(0)));
                if (it == std::end(kMoods)) { c.error = "setMood: neutral, happy, sad, angry, afraid, surprised or disgusted"; return; }
                if (!f) return;
                f->mood = static_cast<Mood>(it - std::begin(kMoods));
                f->moodStrength = std::clamp(c.real(1, 1.0f), 0.0f, 1.3f); }, "setMood(mood, strength, who): what the Face shows: neutral, happy, sad, angry, afraid, surprised, disgusted" },
            { "watch", 0, 2, true, [](C& c) {
                auto* f = anim::faceOf(*c.host.scene, c.args.size() > 1 ? entityOf(c, 1) : c.self);
                if (!f) return;
                const EntityId at = c.args.empty() || c.args[0].kind() != ValueKind::Entity ? ecs::kNullEntity : c.args[0].toEntity();
                f->at.uuid = c.host.scene->isValid(at) ? c.host.scene->uuid(at) : 0; }, "watch(entity, who): the Face looks at it from now on; without an entity it looks where it likes" },
            // ---- T26.4 ----
            { "aimAt", 1, 2, true, [](C& c) {
                Scene& s = *c.host.scene;
                const EntityId who = characterOf(s, c.self);
                if (!s.isValid(who)) return;
                auto* a = get<AimComponent>(c, who);
                if (!a) a = &s.registry().emplace<AimComponent>(who);
                a->at      = {};
                a->point   = pointOf(c, 0).toFloat();
                a->weight  = c.real(1, 1.0f);
                a->enabled = a->weight > 0.0f; }, "aimAt(point, weight): the spine turns so that the pointing bone of Aim points there" },
            { "stopAiming", 0, 0, true, [](C& c) { if (auto* a = get<AimComponent>(c, characterOf(*c.host.scene, c.self))) a->enabled = false; }, "stopAiming()" },
            { "aimed", 0, 1, true, [](C& c) { const auto* a = get<AimComponent>(c, characterOf(*c.host.scene, c.self)); c.result = Value(a && a->enabled && a->inReach && a->off <= c.real(0, 2.0f)); }, "aimed(degrees): true when it points at its target, 2 degrees or as many off" },
            { "bendTo", 1, 4, true, [](C& c) {
                const bool turns = c.args.size() > 1 && !c.args[1].isNil();
                const f32 yaw = turns ? c.real(1) * kDegToRad : 0.0f;
                c.result = Value(anim::bendMove(*c.host.scene, *c.host.assets, c.self, pointOf(c, 0), turns ? &yaw : nullptr, c.real(2, 0.0f), c.real(3, 0.0f))); }, "bendTo(point, degrees, from, to): the action or one-shot that plays ends its way there, between these seconds of its clip; nil = it does not turn" },
            { "ledgeAhead", 0, 3, true, [](C& c) {
                DVec3 edge{};
                f32 yaw = 0.0f;
                if (anim::findLedge(*c.host.scene, c.self, c.real(0, 1.5f), c.real(1, 0.4f), c.real(2, 2.2f), edge, yaw)) c.result = Value(edge.toFloat()); }, "ledgeAhead(reach, lowest, highest): the nearest edge ahead that one can stand on, nil = none" },
            { "hasAnimEvent", 1, 1, true, [](C& c) {
                bool found = false;
                const std::string name = c.text(0);
                eachBelow(c, [&](EntityId e) { if (const auto* s = get<SkinnedMeshComponent>(c, e)) for (const auto& [n, v] : s->firedEvents) found |= n == name; });
                c.result = Value(found); }, "hasAnimEvent(name): in this frame" },
            { "emitBurst", 0, 1, true, [](C& c) { if (auto* p = get<ParticleEmitterComponent>(c, c.self)) p->burstCount += static_cast<u32>((std::max)(0.0, c.number(0, 10.0))); }, "emitBurst(count)" },
            { "emitBurstAt", 1, 2, false, [](C& c) { if (auto* p = get<ParticleEmitterComponent>(c, entityOf(c, 0))) p->pendingBurst += static_cast<u32>((std::max)(0.0, c.number(1, 20.0))); }, "emitBurstAt(entity, count)" },
            { "setEmitterPlaying", 1, 2, false, [](C& c) { const bool on = c.args.size() < 2 || c.args[1].truthy();
                if (auto* p = get<ParticleEmitterComponent>(c, entityOf(c, 0))) p->playing = on;
                if (auto* p = get<EffectComponent>(c, entityOf(c, 0))) p->playing = on; }, "setEmitterPlaying(entity, on): of an emitter or effect" },
            // ---- effects (T25.5) ----
            { "playEffect", 2, 4, false, [](C& c) {
                const u64 id = effectOf(c, 0);
                if (!id) { c.error = std::format("there is no effect '{}'", c.text(0)); return; }
                c.result = Value(vfx::playEffect(*c.host.scene, id, pointOf(c, 1), Quat::identity(), c.args.size() > 2 ? c.args[2].toEntity() : ecs::kNullEntity, c.real(3, 1.0f))); }, "playEffect(effect, position, parent, scale): its entity; it goes when the effect is over" },
            { "setEffectValue", 3, 3, false, [](C& c) {
                auto* p = get<EffectComponent>(c, entityOf(c, 0));
                if (!p) return;
                const bool three = c.args[2].kind() == ValueKind::Vec3;
                const Vec3 v = three ? c.vec(2) : Vec3{ c.real(2), c.real(2), c.real(2) };
                vfx::setEffectValue(*p, c.text(1), Vec4(v, 1.0f)); }, "setEffectValue(entity, name, number or vec3): a parameter of its effect" },
            { "restartEffect", 1, 1, false, [](C& c) { if (auto* p = get<EffectComponent>(c, entityOf(c, 0))) { p->restart = true; p->playing = true; } }, "restartEffect(entity)" },
            { "setLightIntensity", 2, 2, false, [](C& c) { if (auto* l = get<LightComponent>(c, entityOf(c, 0))) l->intensity = (std::max)(0.0f, c.real(1)); }, "setLightIntensity(entity, x)" },
            { "setDecalEmissive", 2, 2, false, [](C& c) { if (auto* d = get<DecalComponent>(c, entityOf(c, 0))) d->emissiveIntensity = (std::max)(0.0f, c.real(1)); }, "setDecalEmissive(entity, x)" },
            { "paramA", 0, 0, false, [](C& c) { number(c, c.instance.params[0]); }, "paramA(): of the Script component" },
            { "paramB", 0, 0, false, [](C& c) { number(c, c.instance.params[1]); }, "paramB(): of the Script component" },
        };
    }

    std::span<const Native> natives() { return kNatives; }

    i32 findNative(std::string_view name)
    {
        static const std::unordered_map<std::string_view, i32> index = [] {
            std::unordered_map<std::string_view, i32> m;
            for (usize i = 0; i < std::size(kNatives); ++i) m[kNatives[i].name] = static_cast<i32>(i);
            return m;
        }();
        const auto it = index.find(name);
        return it == index.end() ? -1 : it->second;
    }
}
