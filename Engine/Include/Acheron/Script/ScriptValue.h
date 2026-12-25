#pragma once
// A value of AcheronScript (T21.3): 16 bytes; strings and lists are shared and counted.
#include <Acheron/Core/Types.h>
#include <Acheron/ECS/Registry.h>
#include <Acheron/Math/Math.h>
#include <bit>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace acheron::script
{
    class Value;
    struct StringObject;
    struct ListObject;

    enum class ValueKind : u32 { Nil, Bool, Number, Vec3, Entity, Asset, String, List };

    class Value
    {
    public:
        Value() noexcept = default;
        Value(bool v) noexcept : m_kind(ValueKind::Bool) { m_word[1] = v ? 1u : 0u; }
        Value(f64 v) noexcept : m_kind(ValueKind::Number) { put(v); }
        Value(f32 v) noexcept : Value(static_cast<f64>(v)) {}
        Value(i32 v) noexcept : Value(static_cast<f64>(v)) {}
        Value(u32 v) noexcept : Value(static_cast<f64>(v)) {}
        Value(const Vec3& v) noexcept : m_kind(ValueKind::Vec3) { std::memcpy(m_word, &v, 12); }
        Value(ecs::EntityId e) noexcept : m_kind(ValueKind::Entity) { put(e); }
        Value(std::string_view s);
        Value(const std::string& s) : Value(std::string_view(s)) {}
        Value(const char* s) : Value(std::string_view(s)) {}
        static Value asset(u64 id) noexcept { Value v; v.m_kind = ValueKind::Asset; v.put(id); return v; }
        static Value list(std::vector<Value> items);

        Value(const Value& o) noexcept { std::memcpy(static_cast<void*>(this), &o, 16); if (shared()) addRef(); }
        Value(Value&& o) noexcept { std::memcpy(static_cast<void*>(this), &o, 16); o.m_kind = ValueKind::Nil; }
        Value& operator=(const Value& o) noexcept
        {
            if (o.shared()) o.addRef();
            if (shared()) release();
            std::memcpy(static_cast<void*>(this), &o, 16);
            return *this;
        }
        Value& operator=(Value&& o) noexcept
        {
            std::swap(m_kind, o.m_kind);
            std::swap(m_word, o.m_word);
            return *this;
        }
        ~Value() { if (shared()) release(); }

        [[nodiscard]] ValueKind kind() const noexcept { return m_kind; }
        [[nodiscard]] bool isNil() const noexcept { return m_kind == ValueKind::Nil; }
        [[nodiscard]] bool isNumber() const noexcept { return m_kind == ValueKind::Number; }
        [[nodiscard]] bool isString() const noexcept { return m_kind == ValueKind::String; }
        // Only for the matching kind:
        [[nodiscard]] bool boolean() const noexcept { return m_word[1] != 0; }
        [[nodiscard]] f64 number() const noexcept { return get<f64>(); }
        [[nodiscard]] Vec3 vec3() const noexcept { Vec3 v; std::memcpy(&v, m_word, 12); return v; }
        [[nodiscard]] u64 assetId() const noexcept { return get<u64>(); }
        [[nodiscard]] const std::string& string() const noexcept;
        [[nodiscard]] std::vector<Value>& items() const noexcept;
        void setAxis(u32 axis, f32 v) noexcept { std::memcpy(&m_word[axis], &v, 4); }

        // For every kind:
        [[nodiscard]] bool truthy() const noexcept;
        [[nodiscard]] f64 toNumber(f64 fallback = 0.0) const noexcept { return m_kind == ValueKind::Number ? number() : (m_kind == ValueKind::Bool ? (boolean() ? 1.0 : 0.0) : fallback); }
        [[nodiscard]] Vec3 toVec3() const noexcept;  // a number fills all three
        [[nodiscard]] ecs::EntityId toEntity() const noexcept { return m_kind == ValueKind::Entity ? get<ecs::EntityId>() : ecs::kNullEntity; }
        [[nodiscard]] std::string toString() const;
        [[nodiscard]] bool operator==(const Value& o) const noexcept;

    private:
        [[nodiscard]] bool shared() const noexcept { return m_kind >= ValueKind::String; }
        void addRef() const noexcept;
        void release() noexcept;
        template <typename T> void put(const T& v) noexcept { static_assert(sizeof(T) == 8); std::memcpy(&m_word[1], &v, 8); }
        template <typename T> [[nodiscard]] T get() const noexcept { static_assert(sizeof(T) == 8); T v; std::memcpy(&v, &m_word[1], 8); return v; }

        ValueKind m_kind{ ValueKind::Nil };
        u32 m_word[3]{};
    };
    static_assert(sizeof(Value) == 16);

    [[nodiscard]] const char* kindName(ValueKind kind) noexcept;
}
