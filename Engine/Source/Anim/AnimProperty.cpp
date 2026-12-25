#include <Acheron/Anim/ClipEdit.h>
#include <Acheron/Reflect/Reflect.h>
#include <Acheron/World/Combat.h>
#include <Acheron/World/Scene.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <mutex>
#include <unordered_map>

// T22.2: curves that move the fields of components. The name of the curve says which: "Light.intensity", "Transform.position.y",
// "Lantern/Light.color.x" (Lantern is an entity below the character).

namespace acheron::anim
{
    using reflect::FieldInfo;
    using reflect::FieldType;
    using reflect::TypeInfo;

    namespace
    {
        struct Target { std::string child, type, field; i32 axis{ -1 }; };

        bool parse(const std::string& name, Target& out)
        {
            const usize slash = name.rfind('/');
            if (slash != std::string::npos) out.child = name.substr(0, slash);
            const std::string rest = slash == std::string::npos ? name : name.substr(slash + 1);
            const usize dot = rest.find('.');
            if (dot == std::string::npos || dot == 0 || dot + 1 >= rest.size()) return false;
            out.type  = rest.substr(0, dot);
            out.field = rest.substr(dot + 1);
            if (out.field.size() > 2 && out.field[out.field.size() - 2] == '.')
            {
                out.axis = out.field.back() - 'x';
                if (out.axis < 0 || out.axis > 2) return false;
                out.field.resize(out.field.size() - 2);
            }
            return true;
        }

        std::string wrongWith(const Target& t)
        {
            const TypeInfo* type = reflect::TypeRegistry::instance().find(t.type);
            if (!type || !type->isComponent) return "There is no component called " + t.type;
            const FieldInfo* f = type->field(t.field);
            if (!f || f->isArray) return t.type + " has no field " + t.field;
            switch (f->type)
            {
                case FieldType::Vec3: case FieldType::Color: case FieldType::Rotation: case FieldType::DVec3:
                    return t.axis < 0 ? t.field + " has three numbers: add .x, .y or .z" : std::string{};
                case FieldType::Bool: case FieldType::Int: case FieldType::UInt: case FieldType::Float: case FieldType::Enum:
                    return t.axis >= 0 ? t.field + " is a single number" : std::string{};
                default: return t.field + " is not a number";
            }
        }

        std::mutex g_lock;
        std::unordered_map<u32, Target> g_targets;  // by the hash of the curve
        std::atomic<bool> g_any{ false };

        f32 get(const FieldInfo& f, void* c, i32 axis)
        {
            switch (f.type)
            {
                case FieldType::Bool:     return f.ref<bool>(c) ? 1.0f : 0.0f;
                case FieldType::Int:
                case FieldType::Enum:     return static_cast<f32>(f.ref<i32>(c));
                case FieldType::UInt:     return static_cast<f32>(f.ref<u32>(c));
                case FieldType::DVec3:    { const DVec3& v = f.ref<DVec3>(c); return static_cast<f32>(axis == 0 ? v.x : axis == 1 ? v.y : v.z); }
                case FieldType::Rotation: return f.ref<Quat>(c).toEulerDegrees()[axis];
                case FieldType::Vec3:
                case FieldType::Color:    return f.ref<Vec3>(c)[axis];
                default:                  return f.ref<f32>(c);
            }
        }
        void set(const FieldInfo& f, void* c, i32 axis, f32 v)
        {
            switch (f.type)
            {
                case FieldType::Bool:     f.ref<bool>(c) = v > 0.5f; break;
                case FieldType::Int:
                case FieldType::Enum:     f.ref<i32>(c) = static_cast<i32>(std::lround(v)); break;
                case FieldType::UInt:     f.ref<u32>(c) = static_cast<u32>((std::max)(0l, std::lround(v))); break;
                case FieldType::DVec3:    { DVec3& p = f.ref<DVec3>(c); (axis == 0 ? p.x : axis == 1 ? p.y : p.z) = v; break; }
                case FieldType::Rotation: { Vec3 e = f.ref<Quat>(c).toEulerDegrees(); e[axis] = v; f.ref<Quat>(c) = Quat::fromEulerDegrees(e); break; }
                case FieldType::Vec3:
                case FieldType::Color:    f.ref<Vec3>(c)[axis] = v; break;
                default:                  f.ref<f32>(c) = v; break;
            }
        }

        ecs::EntityId below(const world::Scene& scene, ecs::EntityId e, const std::string& name)
        {
            for (const ecs::EntityId c : scene.childrenOf(e))
            {
                if (const auto* n = scene.registry().tryGet<world::NameComponent>(c); n && n->name == name) return c;
                if (const ecs::EntityId found = below(scene, c, name); scene.isValid(found)) return found;
            }
            return ecs::kNullEntity;
        }

        // The component a curve of this character means.
        void* find(world::Scene& scene, ecs::EntityId skin, const Target& t, const FieldInfo*& field)
        {
            const TypeInfo* type = reflect::TypeRegistry::instance().find(t.type);
            field = type ? type->field(t.field) : nullptr;
            if (!field || !type->get) return nullptr;
            const ecs::EntityId whole = world::characterOf(scene, skin);
            if (!t.child.empty())
            {
                const ecs::EntityId c = below(scene, scene.isValid(whole) ? whole : skin, t.child);
                return scene.isValid(c) ? type->get(scene.registry(), c) : nullptr;
            }
            if (void* c = type->get(scene.registry(), skin)) return c;
            return scene.isValid(whole) ? type->get(scene.registry(), whole) : nullptr;
        }
    }

    std::string checkProperty(const std::string& name)
    {
        Target t;
        if (!parse(name, t)) return "Write Component.field, for example Light.intensity";
        return wrongWith(t);
    }

    void noteProperties(const content::AnimClipAsset& clip)
    {
        for (const content::FloatCurve& c : clip.curves)
        {
            Target t;
            if (c.name.find('.') == std::string::npos || !parse(c.name, t)) continue;
            const std::lock_guard lock(g_lock);
            g_targets[c.hash ? c.hash : content::morphHash(c.name)] = std::move(t);
            g_any = true;
        }
    }

    void applyProperties(world::Scene& scene)
    {
        if (!g_any) return;
        const std::lock_guard lock(g_lock);
        scene.registry().each<world::SkinnedMeshComponent>([&](ecs::EntityId e, world::SkinnedMeshComponent& sk) {
            if (sk.curves.empty() && sk.animated.empty()) return;
            for (auto& a : sk.animated) a.now = false;
            for (const auto& [hash, value] : sk.curves)
            {
                const auto t = g_targets.find(hash);
                if (t == g_targets.end()) continue;
                const FieldInfo* f = nullptr;
                void* c = find(scene, e, t->second, f);
                if (!c || !wrongWith(t->second).empty()) continue;
                auto kept = std::find_if(sk.animated.begin(), sk.animated.end(), [&](const auto& a) { return a.curve == hash; });
                if (kept == sk.animated.end()) { sk.animated.push_back({ hash, get(*f, c, t->second.axis), true }); }
                else kept->now = true;
                set(*f, c, t->second.axis, value);
            }
            std::erase_if(sk.animated, [&](const auto& a) {
                if (a.now) return false;
                const FieldInfo* f = nullptr;
                if (const auto t = g_targets.find(a.curve); t != g_targets.end())
                    if (void* c = find(scene, e, t->second, f)) set(*f, c, t->second.axis, a.before);
                return true;
            });
        });
    }
}
