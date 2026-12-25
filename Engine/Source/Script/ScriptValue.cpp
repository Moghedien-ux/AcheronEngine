#include <Acheron/Script/ScriptValue.h>
#include <algorithm>
#include <cmath>
#include <format>

namespace acheron::script
{
    // Scripts run on one thread, so the counts are plain numbers.
    struct StringObject { u32 refs{ 1 }; std::string text; };
    struct ListObject { u32 refs{ 1 }; std::vector<Value> items; };

    Value::Value(std::string_view s) : m_kind(ValueKind::String) { put(new StringObject{ 1, std::string(s) }); }

    Value Value::list(std::vector<Value> items)
    {
        Value v;
        v.put(new ListObject{ 1, std::move(items) });
        v.m_kind = ValueKind::List;
        return v;
    }

    const std::string& Value::string() const noexcept { return get<StringObject*>()->text; }
    std::vector<Value>& Value::items() const noexcept { return get<ListObject*>()->items; }

    void Value::addRef() const noexcept
    {
        if (m_kind == ValueKind::String) ++get<StringObject*>()->refs;
        else ++get<ListObject*>()->refs;
    }

    void Value::release() noexcept
    {
        if (m_kind == ValueKind::String) { if (auto* s = get<StringObject*>(); --s->refs == 0) delete s; }
        else if (auto* l = get<ListObject*>(); --l->refs == 0) delete l;
    }

    bool Value::truthy() const noexcept
    {
        switch (m_kind)
        {
            case ValueKind::Nil:    return false;
            case ValueKind::Bool:   return boolean();
            case ValueKind::Number: return number() != 0.0;
            case ValueKind::Vec3:   return vec3().lengthSq() > 0.0f;
            case ValueKind::Entity: return toEntity() != ecs::kNullEntity;
            case ValueKind::Asset:  return assetId() != 0;
            case ValueKind::String: return !string().empty();
            case ValueKind::List:   return !items().empty();
        }
        return false;
    }

    Vec3 Value::toVec3() const noexcept
    {
        if (m_kind == ValueKind::Vec3) return vec3();
        const f32 s = static_cast<f32>(toNumber());
        return { s, s, s };
    }

    std::string Value::toString() const
    {
        switch (m_kind)
        {
            case ValueKind::Nil:    return "nil";
            case ValueKind::Bool:   return boolean() ? "true" : "false";
            case ValueKind::Number: return number() == std::floor(number()) && std::abs(number()) < 1e15 ? std::format("{:.0f}", number()) : std::format("{:.4g}", number());
            case ValueKind::Vec3:   { const Vec3 v = vec3(); return std::format("({:.3f}, {:.3f}, {:.3f})", v.x, v.y, v.z); }
            case ValueKind::Entity: return truthy() ? std::format("entity {}", toEntity().index) : "no entity";
            case ValueKind::Asset:  return std::format("asset {:x}", assetId());
            case ValueKind::String: return string();
            case ValueKind::List:
            {
                std::string out = "[";
                for (usize i = 0; i < items().size() && i < 32; ++i)
                    out += (i ? ", " : "") + (items()[i].m_kind == ValueKind::List ? std::string("[...]") : items()[i].toString());
                return out + "]";
            }
        }
        return {};
    }

    bool Value::operator==(const Value& o) const noexcept
    {
        if (m_kind != o.m_kind)
        {
            const auto numeric = [](const Value& v) { return v.m_kind == ValueKind::Number || v.m_kind == ValueKind::Bool; };
            if (numeric(*this) && numeric(o)) return toNumber() == o.toNumber();
            // "if (target == nil)" is true for an entity or asset that is none
            const Value& other = isNil() ? o : *this;
            return (isNil() || o.isNil()) && (other.m_kind == ValueKind::Entity || other.m_kind == ValueKind::Asset) && !other.truthy();
        }
        switch (m_kind)
        {
            case ValueKind::Nil:    return true;
            case ValueKind::Bool:   return boolean() == o.boolean();
            case ValueKind::Number: return std::abs(number() - o.number()) < 1e-9;
            case ValueKind::Vec3:   return vec3().x == o.vec3().x && vec3().y == o.vec3().y && vec3().z == o.vec3().z;
            case ValueKind::Entity: return toEntity() == o.toEntity();
            case ValueKind::Asset:  return assetId() == o.assetId();
            case ValueKind::String: return string() == o.string();
            case ValueKind::List:   return &items() == &o.items() || items() == o.items();
        }
        return false;
    }

    const char* kindName(ValueKind kind) noexcept
    {
        static constexpr const char* kNames[] = { "nil", "a bool", "a number", "a vec3", "an entity", "an asset", "a string", "a list" };
        return kNames[static_cast<u32>(kind)];
    }
}
