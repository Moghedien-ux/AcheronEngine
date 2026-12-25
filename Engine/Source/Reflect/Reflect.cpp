#include <Acheron/Reflect/Reflect.h>
#include <Acheron/Entity/EntityClass.h>
#include <cstdio>
#include <cstdlib>
#include <memory>

namespace acheron::reflect
{
    static TypeRegistry* s_hostTypes = nullptr;

    TypeRegistry& TypeRegistry::instance()
    {
        static TypeRegistry s;
        return s_hostTypes ? *s_hostTypes : s;
    }

    void TypeRegistry::share(TypeRegistry* host) { s_hostTypes = host; }

    TypeInfo& TypeRegistry::add(TypeInfo info)
    {
        for (auto& t : m_types)
        {
            if (t->name == info.name)
            {
                *t = std::move(info);
                return *t;
            }
        }
        m_types.push_back(std::make_unique<TypeInfo>(std::move(info)));
        return *m_types.back();
    }

    const TypeInfo* TypeRegistry::find(std::string_view name) const noexcept
    {
        for (const auto& t : m_types) if (t->name == name) return t.get();
        return nullptr;
    }

    std::vector<const TypeInfo*> TypeRegistry::components() const
    {
        std::vector<const TypeInfo*> out;
        for (const auto& t : m_types) if (t->isComponent) out.push_back(t.get());
        return out;
    }

    namespace
    {
        JsonValue vec3ToJson(const Vec3& v) { return JsonValue::Array{ JsonValue(v.x), JsonValue(v.y), JsonValue(v.z) }; }
        Vec3 vec3FromJson(const JsonValue& j, const Vec3& fallback)
        {
            if (!j.isArray() || j.size() < 3) return fallback;
            return { j[0].asFloat(), j[1].asFloat(), j[2].asFloat() };
        }
    }

    namespace
    {
        // Calls fn with a null pointer of the C++ type that holds a field's value (or one element of it).
        template <typename Fn>
        void withElementType(FieldType t, Fn&& fn)
        {
            switch (t)
            {
                case FieldType::Bool:     fn(static_cast<u8*>(nullptr)); break;  // a bool in memory; std::vector<u8> as an array
                case FieldType::Int:
                case FieldType::Enum:     fn(static_cast<i32*>(nullptr)); break;
                case FieldType::UInt:     fn(static_cast<u32*>(nullptr)); break;
                case FieldType::Float:    fn(static_cast<f32*>(nullptr)); break;
                case FieldType::Vec3:
                case FieldType::Color:    fn(static_cast<Vec3*>(nullptr)); break;
                case FieldType::Rotation: fn(static_cast<Quat*>(nullptr)); break;
                case FieldType::String:   fn(static_cast<std::string*>(nullptr)); break;
                case FieldType::Asset:    fn(static_cast<AssetRef*>(nullptr)); break;
                case FieldType::DVec3:    fn(static_cast<DVec3*>(nullptr)); break;
                case FieldType::Entity:   fn(static_cast<EntityRef*>(nullptr)); break;
            }
        }
        template <typename Fn>
        void withValueType(const FieldInfo& f, Fn&& fn)
        {
            withElementType(f.type, [&]<typename T>(T* t) {
                if (f.isArray) fn(static_cast<std::vector<T>*>(nullptr));
                else fn(t);
            });
        }
        static_assert(sizeof(bool) == sizeof(u8));

        template <typename T>
        bool same(const T& a, const T& b)
        {
            if constexpr (std::is_same_v<T, Vec3>) return a.x == b.x && a.y == b.y && a.z == b.z;
            else if constexpr (std::is_same_v<T, Quat>) return a.x == b.x && a.y == b.y && a.z == b.z && a.w == b.w;
            else return a == b;
        }

        JsonValue elementToJson(const FieldInfo& f, const void* v, const AssetResolver* assets)
        {
            switch (f.type)
            {
                case FieldType::Bool:   return *static_cast<const bool*>(v);
                case FieldType::Int:    return *static_cast<const i32*>(v);
                case FieldType::UInt:   return *static_cast<const u32*>(v);
                case FieldType::Float:  return *static_cast<const f32*>(v);
                case FieldType::Vec3:
                case FieldType::Color:  return vec3ToJson(*static_cast<const Vec3*>(v));
                case FieldType::DVec3:
                {
                    const DVec3& d = *static_cast<const DVec3*>(v);
                    return JsonValue::Array{ JsonValue(d.x), JsonValue(d.y), JsonValue(d.z) };
                }
                case FieldType::Rotation:
                {
                    const Quat& q = *static_cast<const Quat*>(v);
                    return JsonValue::Array{ JsonValue(q.x), JsonValue(q.y), JsonValue(q.z), JsonValue(q.w) };
                }
                case FieldType::String: return *static_cast<const std::string*>(v);
                case FieldType::Enum:
                {
                    const i32 e = *static_cast<const i32*>(v);
                    return (e >= 0 && static_cast<usize>(e) < f.enumNames.size()) ? JsonValue(f.enumNames[static_cast<usize>(e)]) : JsonValue(e);
                }
                case FieldType::Asset:
                {
                    const AssetRef& a = *static_cast<const AssetRef*>(v);
                    return (a.isValid() && assets && assets->pathOf) ? JsonValue(assets->pathOf(a.id)) : JsonValue(nullptr);
                }
                case FieldType::Entity:
                {
                    const EntityRef& e = *static_cast<const EntityRef*>(v);
                    char buf[24];
                    std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(e.uuid));
                    return e.isValid() ? JsonValue(buf) : JsonValue(nullptr);
                }
            }
            return {};
        }

        void elementFromJson(const FieldInfo& f, void* v, const JsonValue& j, const AssetResolver* assets)
        {
            switch (f.type)
            {
                case FieldType::Bool:   { bool& b = *static_cast<bool*>(v); b = j.asBool(b); break; }
                case FieldType::Int:    { i32& i = *static_cast<i32*>(v); i = j.asInt(i); break; }
                case FieldType::UInt:   { u32& u = *static_cast<u32*>(v); u = j.asUint(u); break; }
                case FieldType::Float:  { f32& x = *static_cast<f32*>(v); x = j.asFloat(x); break; }
                case FieldType::Vec3:
                case FieldType::Color:  { Vec3& x = *static_cast<Vec3*>(v); x = vec3FromJson(j, x); break; }
                case FieldType::DVec3:
                    if (j.isArray() && j.size() >= 3) *static_cast<DVec3*>(v) = { j[0].asNumber(), j[1].asNumber(), j[2].asNumber() };
                    break;
                case FieldType::Rotation:
                    if (j.isArray() && j.size() == 4)
                    {
                        *static_cast<Quat*>(v) = Quat{ j[0].asFloat(), j[1].asFloat(), j[2].asFloat(), j[3].asFloat() }.normalized();
                    }
                    break;
                case FieldType::String: if (j.isString()) *static_cast<std::string*>(v) = j.asString(); break;
                case FieldType::Enum:
                    if (j.isString())
                    {
                        for (usize i = 0; i < f.enumNames.size(); ++i)
                        {
                            if (f.enumNames[i] == j.asString()) *static_cast<i32*>(v) = static_cast<i32>(i);
                        }
                    }
                    else if (j.isNumber())
                    {
                        *static_cast<i32*>(v) = j.asInt();
                    }
                    break;
                case FieldType::Asset:
                    if (j.isString() && assets && assets->idOf) static_cast<AssetRef*>(v)->id = assets->idOf(j.asString(), f.assetKind);
                    else if (j.isNull()) static_cast<AssetRef*>(v)->id = 0;
                    break;
                case FieldType::Entity:
                    // "node:Panel/Handle" in a class file: a part of the same class
                    if (j.isString() && j.asString().starts_with("node:")) static_cast<EntityRef*>(v)->uuid = entity::nodeUuid(entity::kTemplateRoot, std::string_view(j.asString()).substr(5));
                    else if (j.isString()) static_cast<EntityRef*>(v)->uuid = std::strtoull(j.asString().c_str(), nullptr, 16);
                    else if (j.isNull()) static_cast<EntityRef*>(v)->uuid = 0;
                    break;
            }
        }
    }

    JsonValue valueToJson(const FieldInfo& f, const void* value, const AssetResolver* assets)
    {
        if (!f.isArray) return elementToJson(f, value, assets);
        JsonValue::Array out;
        const usize n = arraySize(f, value);
        out.reserve(n);
        for (usize i = 0; i < n; ++i) out.push_back(elementToJson(f, arrayAt(f, const_cast<void*>(value), i), assets));
        return JsonValue(std::move(out));
    }

    void valueFromJson(const FieldInfo& f, void* value, const JsonValue& json, const AssetResolver* assets)
    {
        if (!f.isArray) { elementFromJson(f, value, json, assets); return; }
        if (!json.isArray()) return;
        arrayResize(f, value, 0);
        arrayResize(f, value, json.size());
        for (usize i = 0; i < json.size(); ++i) elementFromJson(f, arrayAt(f, value, i), json[i], assets);
    }

    std::string uuidText(u64 uuid)
    {
        char text[24];
        std::snprintf(text, sizeof(text), "%016llx", static_cast<unsigned long long>(uuid));
        return text;
    }
    u64 uuidOf(const std::string& text) { return text.empty() ? 0 : std::strtoull(text.c_str(), nullptr, 16); }

    JsonValue toJson(const TypeInfo& type, const void* object, const AssetResolver* assets)
    {
        JsonValue::Object obj;
        for (const FieldInfo& f : type.fields) obj[f.name] = valueToJson(f, static_cast<const u8*>(object) + f.offset, assets);
        return JsonValue(std::move(obj));
    }

    void fromJson(const TypeInfo& type, void* object, const JsonValue& json, const AssetResolver* assets)
    {
        if (!json.isObject()) return;
        for (const FieldInfo& f : type.fields)
        {
            if (!json.contains(f.name)) continue;  // missing keys keep defaults (forward compatible)
            valueFromJson(f, static_cast<u8*>(object) + f.offset, json[f.name], assets);
        }
    }

    bool equalValue(const FieldInfo& f, const void* a, const void* b)
    {
        bool equal = true;
        withElementType(f.type, [&]<typename T>(T*) {
            if (!f.isArray) { equal = same(*static_cast<const T*>(a), *static_cast<const T*>(b)); return; }
            const auto& x = *static_cast<const std::vector<T>*>(a);
            const auto& y = *static_cast<const std::vector<T>*>(b);
            equal = x.size() == y.size();
            for (usize i = 0; equal && i < x.size(); ++i) equal = same(x[i], y[i]);
        });
        return equal;
    }

    void copyValue(const FieldInfo& f, void* to, const void* from)
    {
        withValueType(f, [&]<typename T>(T*) { *static_cast<T*>(to) = *static_cast<const T*>(from); });
    }

    usize arraySize(const FieldInfo& f, const void* array)
    {
        usize n = 0;
        withElementType(f.type, [&]<typename T>(T*) { n = static_cast<const std::vector<T>*>(array)->size(); });
        return n;
    }

    void arrayResize(const FieldInfo& f, void* array, usize count)
    {
        withElementType(f.type, [&]<typename T>(T*) { static_cast<std::vector<T>*>(array)->resize(count); });
    }

    void arrayErase(const FieldInfo& f, void* array, usize index)
    {
        withElementType(f.type, [&]<typename T>(T*) {
            auto& v = *static_cast<std::vector<T>*>(array);
            if (index < v.size()) v.erase(v.begin() + static_cast<std::ptrdiff_t>(index));
        });
    }

    void* arrayAt(const FieldInfo& f, void* array, usize index)
    {
        void* at = nullptr;
        withElementType(f.type, [&]<typename T>(T*) { at = static_cast<std::vector<T>*>(array)->data() + index; });
        return at;
    }

    FieldInfo elementOf(const FieldInfo& f)
    {
        FieldInfo e = f;
        e.offset  = 0;
        e.isArray = false;
        return e;
    }

    void eachEntityRef(const TypeInfo& type, void* object, const std::function<void(EntityRef&)>& fn)
    {
        for (const FieldInfo& f : type.fields)
        {
            if (f.type != FieldType::Entity) continue;
            void* v = static_cast<u8*>(object) + f.offset;
            if (!f.isArray) fn(*static_cast<EntityRef*>(v));
            else for (EntityRef& e : *static_cast<std::vector<EntityRef>*>(v)) fn(e);
        }
    }

    std::shared_ptr<const TypeInfo> makeDynamicType(std::string name, const TypeInfo* base, std::vector<FieldInfo> fields)
    {
        auto type = std::make_shared<TypeInfo>();
        type->displayName = name;
        type->name        = std::move(name);
        if (base)
        {
            type->fields = base->fields;
            type->size   = base->size;
        }
        for (FieldInfo& f : fields)
        {
            withValueType(f, [&]<typename T>(T*) {
                static_assert(alignof(T) <= alignof(u64));
                f.offset   = (type->size + static_cast<u32>(alignof(T)) - 1) / static_cast<u32>(alignof(T)) * static_cast<u32>(alignof(T));
                type->size = f.offset + static_cast<u32>(sizeof(T));
            });
            type->fields.push_back(std::move(f));
        }
        return type;
    }

    DynamicObject::DynamicObject(std::shared_ptr<const TypeInfo> type) : m_type(std::move(type))
    {
        if (!m_type) return;
        m_data = std::make_unique<u64[]>((m_type->size + 7) / 8);
        for (const FieldInfo& f : m_type->fields)
        {
            withValueType(f, [&]<typename T>(T*) { ::new (static_cast<void*>(reinterpret_cast<u8*>(m_data.get()) + f.offset)) T(); });
        }
    }

    DynamicObject::DynamicObject(const DynamicObject& o) : DynamicObject(o.m_type)
    {
        if (!m_type) return;
        for (const FieldInfo& f : m_type->fields)
            copyValue(f, reinterpret_cast<u8*>(m_data.get()) + f.offset, reinterpret_cast<const u8*>(o.m_data.get()) + f.offset);
    }

    DynamicObject& DynamicObject::operator=(const DynamicObject& o)
    {
        if (this != &o) *this = DynamicObject(o);
        return *this;
    }

    DynamicObject& DynamicObject::operator=(DynamicObject&& o) noexcept
    {
        if (this == &o) return *this;
        reset();
        m_type = std::move(o.m_type);
        m_data = std::move(o.m_data);
        return *this;
    }

    void DynamicObject::reset() noexcept
    {
        if (m_type && m_data)
        {
            for (const FieldInfo& f : m_type->fields)
                withValueType(f, [&]<typename T>(T*) { std::destroy_at(reinterpret_cast<T*>(reinterpret_cast<u8*>(m_data.get()) + f.offset)); });
        }
        m_data.reset();
        m_type.reset();
    }
}
