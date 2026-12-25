#pragma once
// =====================================================================================
// Acheron Reflect — lightweight static reflection.
// Describing a struct once gives you, for free:
//   * an auto-generated editor inspector (widget per field, ranges, tooltips)
//   * JSON serialization (scenes, prefabs, undo snapshots, materials)
//   * type-erased component operations (add / remove / get on any entity)
//
//   reflect::TypeBuilder<RotatorComponent>("Rotator", "Rotator")
//       .field("axis", &RotatorComponent::axis).speed(0.01f)
//       .field("degreesPerSecond", &RotatorComponent::degreesPerSecond, "Speed").range(-720, 720)
//       .component();
// =====================================================================================

#include <Acheron/Core/Json.h>
#include <Acheron/ECS/Registry.h>
#include <Acheron/Math/Math.h>
#include <functional>
#include <memory>
#include <string>
#include <type_traits>
#include <vector>

namespace acheron::entity { class ClassLibrary; }

namespace acheron::reflect
{
    enum class FieldType : u8
    {
        Bool,
        Int,
        UInt,
        Float,
        Vec3,
        Color,     // Vec3 edited as a colour
        Rotation,  // Quat edited as Euler degrees
        String,
        Asset,     // AssetRef
        Enum,      // i32-backed enum with names
        DVec3,     // T10.1: double position
        Entity,    // T21.1: EntityRef
    };

    enum class AssetKind : u8
    {
        Mesh = 0,
        Material,
        Texture,
        Skeleton,
        AnimClip,
        Audio,
        Script,
        Prefab,
        MaterialGraph,
        Any,
        Class,  // T21.1: entity class (.achclass)
        AnimGraph,  // T22.4: animation state-machine graph (.achanimgraph)
        Effect,     // T25.5: particle effect (.achfx)
        Sound,      // T25.6: sound, music or mixer (.achsound, .achmusic, .achmix)
        Sprite,     // T25.7: frames of an image, flipbooks, tiles (.achsprite)
        Weather,    // T26.1: a kind of weather (.achweather)
    };

    // A reference to an asset by stable path id (see content::AssetDatabase).
    struct AssetRef
    {
        u64 id{ 0 };
        [[nodiscard]] bool isValid() const noexcept { return id != 0; }
        bool operator==(const AssetRef&) const = default;
    };

    // T21.1: a reference to another entity by its uuid; survives saving, copying and undo (see world::Scene::findByUuid).
    struct EntityRef
    {
        u64 uuid{ 0 };
        [[nodiscard]] bool isValid() const noexcept { return uuid != 0; }
        bool operator==(const EntityRef&) const = default;
    };

    struct FieldInfo
    {
        std::string name;    // serialization key
        std::string label;   // inspector label
        std::string tooltip;
        FieldType type{ FieldType::Float };
        u32 offset{ 0 };
        f32 min{ 0.0f }, max{ 0.0f };  // min == max => unbounded
        f32 speed{ 0.1f };
        AssetKind assetKind{ AssetKind::Any };
        std::vector<std::string> enumNames;
        std::string choices;  // T25.1: a list of the project that a text or number is picked from ("physics.layers", "physics.materials")
        bool hidden{ false };
        bool isArray{ false };  // T21.1: the member is a std::vector of `type` (see arraySize / arrayAt); of Bool: std::vector<u8>

        template <typename T>
        [[nodiscard]] T& ref(void* object) const noexcept { return *reinterpret_cast<T*>(static_cast<u8*>(object) + offset); }
        template <typename T>
        [[nodiscard]] const T& ref(const void* object) const noexcept { return *reinterpret_cast<const T*>(static_cast<const u8*>(object) + offset); }
    };

    // Asset path <-> id resolution used when (de)serializing AssetRefs.
    struct AssetResolver
    {
        std::function<std::string(u64)> pathOf;
        std::function<u64(const std::string&, AssetKind)> idOf;  // may load on demand
        entity::ClassLibrary* classes{ nullptr };                // T21.1: class instances are saved as differences from their class
    };

    struct TypeInfo
    {
        std::string name;         // stable id, used in files
        std::string displayName;  // inspector header
        u32 size{ 0 };
        std::vector<FieldInfo> fields;

        // Component operations (null for plain reflected structs).
        bool isComponent{ false };
        bool userAddable{ true };
        std::function<void*(ecs::Registry&, ecs::EntityId)> add;
        std::function<void*(ecs::Registry&, ecs::EntityId)> get;  // null if absent
        std::function<void(ecs::Registry&, ecs::EntityId)> remove;
        // T21.1: an object of the type outside of the registry (class templates), and copying one over another
        std::function<std::shared_ptr<void>()> make;
        std::function<void(void*, const void*)> assign;

        [[nodiscard]] const FieldInfo* field(std::string_view n) const noexcept
        {
            for (const auto& f : fields) if (f.name == n) return &f;
            return nullptr;
        }
    };

    class TypeRegistry
    {
    public:
        static TypeRegistry& instance();
        static void share(TypeRegistry* host);  // T21.3: see Entity/GameModule.h
        TypeInfo& add(TypeInfo info);
        [[nodiscard]] const TypeInfo* find(std::string_view name) const noexcept;
        [[nodiscard]] const std::vector<std::unique_ptr<TypeInfo>>& types() const noexcept { return m_types; }
        [[nodiscard]] std::vector<const TypeInfo*> components() const;

    private:
        std::vector<std::unique_ptr<TypeInfo>> m_types;
    };

    // Field type deduction from the C++ member type.
    template <typename M>
    constexpr FieldType deduceFieldType()
    {
        if constexpr (std::is_same_v<M, bool>) return FieldType::Bool;
        else if constexpr (std::is_same_v<M, i32>) return FieldType::Int;
        else if constexpr (std::is_same_v<M, u32>) return FieldType::UInt;
        else if constexpr (std::is_same_v<M, f32>) return FieldType::Float;
        else if constexpr (std::is_same_v<M, Vec3>) return FieldType::Vec3;
        else if constexpr (std::is_same_v<M, DVec3>) return FieldType::DVec3;
        else if constexpr (std::is_same_v<M, Quat>) return FieldType::Rotation;
        else if constexpr (std::is_same_v<M, std::string>) return FieldType::String;
        else if constexpr (std::is_same_v<M, AssetRef>) return FieldType::Asset;
        else if constexpr (std::is_same_v<M, EntityRef>) return FieldType::Entity;
        else if constexpr (std::is_enum_v<M> && sizeof(M) == 4) return FieldType::Enum;
        else static_assert(sizeof(M) == 0, "Unsupported reflected field type");
    }

    template <typename M>
    struct ArrayElement { using type = M; static constexpr bool isArray = false; };
    template <typename E>
    struct ArrayElement<std::vector<E>>
    {
        static_assert(!std::is_same_v<E, bool>, "std::vector<bool> has no elements to point to");
        using type = E;
        static constexpr bool isArray = true;
    };

    template <typename T>
    class TypeBuilder
    {
    public:
        TypeBuilder(std::string name, std::string displayName)
        {
            m_info.name        = std::move(name);
            m_info.displayName = std::move(displayName);
            m_info.size        = static_cast<u32>(sizeof(T));
        }

        template <typename M>
        TypeBuilder& field(std::string name, M T::*member, std::string label = {})
        {
            static_assert(std::is_default_constructible_v<T>);
            const T probe{};
            FieldInfo f{};
            f.offset = static_cast<u32>(reinterpret_cast<const u8*>(&(probe.*member)) - reinterpret_cast<const u8*>(&probe));
            f.type    = deduceFieldType<typename ArrayElement<M>::type>();
            f.isArray = ArrayElement<M>::isArray;
            f.label  = label.empty() ? name : std::move(label);
            f.name   = std::move(name);
            m_info.fields.push_back(std::move(f));
            return *this;
        }

        TypeBuilder& range(f32 mn, f32 mx) { last().min = mn; last().max = mx; return *this; }
        TypeBuilder& speed(f32 s) { last().speed = s; return *this; }
        TypeBuilder& color() { last().type = FieldType::Color; return *this; }
        TypeBuilder& asset(AssetKind k) { last().assetKind = k; return *this; }
        TypeBuilder& tooltip(std::string t) { last().tooltip = std::move(t); return *this; }
        TypeBuilder& hidden() { last().hidden = true; return *this; }
        TypeBuilder& choices(std::string list) { last().choices = std::move(list); return *this; }
        TypeBuilder& enumNames(std::vector<std::string> names) { last().enumNames = std::move(names); return *this; }

        // Registers T as an ECS component type.
        const TypeInfo& component(bool userAddable = true)
        {
            m_info.isComponent = true;
            m_info.userAddable = userAddable;
            m_info.add    = [](ecs::Registry& r, ecs::EntityId e) -> void* { return &r.emplace<T>(e); };
            m_info.get    = [](ecs::Registry& r, ecs::EntityId e) -> void* { return r.tryGet<T>(e); };
            m_info.remove = [](ecs::Registry& r, ecs::EntityId e) { r.remove<T>(e); };
            m_info.make   = []() -> std::shared_ptr<void> { return std::make_shared<T>(); };
            m_info.assign = [](void* to, const void* from) { *static_cast<T*>(to) = *static_cast<const T*>(from); };
            return TypeRegistry::instance().add(std::move(m_info));
        }

        const TypeInfo& type() { return TypeRegistry::instance().add(std::move(m_info)); }
        [[nodiscard]] TypeInfo build() { return std::move(m_info); }  // T21.3: without registering it

    private:
        FieldInfo& last() { return m_info.fields.back(); }
        TypeInfo m_info;
    };

    // The uuid of an entity as files have it.
    [[nodiscard]] std::string uuidText(u64 uuid);
    [[nodiscard]] u64 uuidOf(const std::string& text);  // 0 = none

    // Reflection-driven JSON.
    [[nodiscard]] JsonValue toJson(const TypeInfo& type, const void* object, const AssetResolver* assets);
    void fromJson(const TypeInfo& type, void* object, const JsonValue& json, const AssetResolver* assets);

    // ---- T21.1: one field's value, `value` = its address ---------------------------------------------------------------
    [[nodiscard]] JsonValue valueToJson(const FieldInfo& f, const void* value, const AssetResolver* assets);
    void valueFromJson(const FieldInfo& f, void* value, const JsonValue& json, const AssetResolver* assets);
    [[nodiscard]] bool equalValue(const FieldInfo& f, const void* a, const void* b);
    void copyValue(const FieldInfo& f, void* to, const void* from);
    // Arrays: `array` = address of the vector. An element is read and written with elementOf(f).
    [[nodiscard]] usize arraySize(const FieldInfo& f, const void* array);
    void arrayResize(const FieldInfo& f, void* array, usize count);
    void arrayErase(const FieldInfo& f, void* array, usize index);
    [[nodiscard]] void* arrayAt(const FieldInfo& f, void* array, usize index);
    [[nodiscard]] FieldInfo elementOf(const FieldInfo& f);
    // Calls fn(EntityRef&) for each reference in the object, those in arrays included.
    void eachEntityRef(const TypeInfo& type, void* object, const std::function<void(EntityRef&)>& fn);

    // A type made at run time: places the fields behind those of `base` (whose offsets stay as they are).
    [[nodiscard]] std::shared_ptr<const TypeInfo> makeDynamicType(std::string name, const TypeInfo* base, std::vector<FieldInfo> fields);

    // An object of such a type.
    class DynamicObject
    {
    public:
        DynamicObject() = default;
        explicit DynamicObject(std::shared_ptr<const TypeInfo> type);
        DynamicObject(const DynamicObject& o);
        DynamicObject(DynamicObject&& o) noexcept = default;
        DynamicObject& operator=(const DynamicObject& o);
        DynamicObject& operator=(DynamicObject&& o) noexcept;
        ~DynamicObject() { reset(); }

        [[nodiscard]] const TypeInfo* type() const noexcept { return m_type.get(); }
        [[nodiscard]] const std::shared_ptr<const TypeInfo>& sharedType() const noexcept { return m_type; }
        [[nodiscard]] void* data() noexcept { return m_data.get(); }
        [[nodiscard]] const void* data() const noexcept { return m_data.get(); }
        // The address of a field, or null when there is none of this name and type.
        template <typename T>
        [[nodiscard]] T* find(std::string_view name) noexcept
        {
            const FieldInfo* f = m_type ? m_type->field(name) : nullptr;
            return f && f->type == deduceFieldType<typename ArrayElement<T>::type>() && f->isArray == ArrayElement<T>::isArray ? &f->ref<T>(data()) : nullptr;
        }

    private:
        void reset() noexcept;
        std::shared_ptr<const TypeInfo> m_type;
        std::unique_ptr<u64[]> m_data;  // every field type is aligned to at most 8 bytes
    };
}
