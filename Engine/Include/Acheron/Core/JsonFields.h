#pragma once
// Reading and writing plain structures as JSON from one description: a function  template <typename F> void describe(F& f, T& v) { f("name", v.name); ... }
// next to the type (in its namespace). What is as usual is not written.
#include <Acheron/Core/JsonWriter.h>
#include <Acheron/Core/Types.h>
#include <Acheron/Math/Math.h>
#include <format>
#include <optional>
#include <string>
#include <type_traits>
#include <vector>

namespace acheron::json
{
    struct FieldReader
    {
        const JsonValue& j;
        bool has(const char* key) const { return j.isObject() && j.contains(key); }
        void operator()(const char* key, bool& v) { if (has(key)) v = j[key].asBool(v); }
        void operator()(const char* key, i32& v) { if (has(key)) v = j[key].asInt(v); }
        void operator()(const char* key, f32& v) { if (has(key)) v = j[key].asFloat(v); }
        void operator()(const char* key, std::string& v) { if (has(key)) v = j[key].asString(); }
        template <typename E> requires std::is_enum_v<E>
        void operator()(const char* key, E& v) { i32 i = static_cast<i32>(v); (*this)(key, i); v = static_cast<E>(i); }
        void operator()(const char* key, std::vector<Vec2>& v) { if (!has(key)) return; v.clear(); for (const JsonValue& p : j[key].asArray()) v.push_back({ p[0].asFloat(), p[1].asFloat() }); }
        void operator()(const char* key, std::vector<i32>& v) { if (!has(key)) return; v.clear(); for (const JsonValue& p : j[key].asArray()) v.push_back(p.asInt()); }
        template <typename T>
        void operator()(const char* key, std::vector<T>& v) { if (!has(key)) return; v.clear(); for (const JsonValue& p : j[key].asArray()) { FieldReader r{ p }; describe(r, v.emplace_back()); } }
    };

    template <typename T>
    struct FieldWriter
    {
        JsonValue::Object o;
        const T& now;
        const T usual{};
        template <typename V>
        static JsonValue value(const V& v)
        {
            if constexpr (std::is_enum_v<V>) return JsonValue(static_cast<i32>(v));
            else return JsonValue(v);
        }
        template <typename V> requires(!requires(V v) { v.emplace_back(); } || std::is_same_v<V, std::string>)
        void operator()(const char* key, V& v)
        {
            const V& u = *reinterpret_cast<const V*>(reinterpret_cast<const char*>(&usual) + (reinterpret_cast<const char*>(&v) - reinterpret_cast<const char*>(&now)));
            if (!(v == u)) o[key] = value(v);
        }
        void operator()(const char* key, std::vector<Vec2>& v)
        {
            JsonValue::Array a;
            for (const Vec2& p : v) a.push_back(JsonValue(JsonValue::Array{ JsonValue(p.x), JsonValue(p.y) }));
            if (!a.empty()) o[key] = JsonValue(std::move(a));
        }
        void operator()(const char* key, std::vector<i32>& v)
        {
            JsonValue::Array a;
            for (const i32 x : v) a.push_back(JsonValue(x));
            if (!a.empty()) o[key] = JsonValue(std::move(a));
        }
        template <typename V>
        void operator()(const char* key, std::vector<V>& v)
        {
            JsonValue::Array a;
            for (V& x : v) { FieldWriter<V> w{ {}, x }; describe(w, x); a.push_back(JsonValue(std::move(w.o))); }
            if (!a.empty()) o[key] = JsonValue(std::move(a));
        }
    };

    template <typename T>
    std::string writeFields(const T& v, const char* format)
    {
        T copy = v;
        FieldWriter<T> w{ {}, copy };
        describe(w, copy);
        w.o["format"]  = format;
        w.o["version"] = 1;
        return json::write(JsonValue(std::move(w.o)));
    }
    template <typename T>
    std::optional<T> readFields(const std::string& text, const char* format, const char* what, std::string& error)
    {
        error.clear();
        const auto parsed = JsonValue::parse(text);
        if (!parsed) { error = parsed.error(); return std::nullopt; }
        if ((*parsed)["format"].asString() != format) { error = std::format("this is not {}", what); return std::nullopt; }
        T v;
        FieldReader r{ *parsed };
        describe(r, v);
        return v;
    }
}
