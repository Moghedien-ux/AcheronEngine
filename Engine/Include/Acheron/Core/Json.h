#pragma once

#include <Acheron/Core/Types.h>
#include <map>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace acheron
{
    class JsonValue final
    {
    public:
        using Array  = std::vector<JsonValue>;
        using Object = std::map<std::string, JsonValue, std::less<>>;
        using Storage = std::variant<std::nullptr_t, bool, f64, std::string, Array, Object>;

        JsonValue() : m_data(nullptr) {}
        JsonValue(std::nullptr_t) : m_data(nullptr) {}
        JsonValue(bool b) : m_data(b) {}
        JsonValue(i32 n) : m_data(static_cast<f64>(n)) {}
        JsonValue(u32 n) : m_data(static_cast<f64>(n)) {}
        JsonValue(f32 n) : m_data(static_cast<f64>(n)) {}
        JsonValue(f64 n) : m_data(n) {}
        JsonValue(std::string s) : m_data(std::move(s)) {}
        JsonValue(const char* s) : m_data(std::string(s)) {}
        JsonValue(Array a) : m_data(std::move(a)) {}
        JsonValue(Object o) : m_data(std::move(o)) {}

        [[nodiscard]] bool isNull()   const noexcept { return std::holds_alternative<std::nullptr_t>(m_data); }
        [[nodiscard]] bool isBool()   const noexcept { return std::holds_alternative<bool>(m_data); }
        [[nodiscard]] bool isNumber() const noexcept { return std::holds_alternative<f64>(m_data); }
        [[nodiscard]] bool isString() const noexcept { return std::holds_alternative<std::string>(m_data); }
        [[nodiscard]] bool isArray()  const noexcept { return std::holds_alternative<Array>(m_data); }
        [[nodiscard]] bool isObject() const noexcept { return std::holds_alternative<Object>(m_data); }

        [[nodiscard]] bool asBool(bool fallback = false) const noexcept
        {
            return isBool() ? std::get<bool>(m_data) : fallback;
        }
        [[nodiscard]] f64 asNumber(f64 fallback = 0.0) const noexcept
        {
            return isNumber() ? std::get<f64>(m_data) : fallback;
        }
        [[nodiscard]] f32 asFloat(f32 fallback = 0.0f) const noexcept
        {
            return static_cast<f32>(asNumber(static_cast<f64>(fallback)));
        }
        [[nodiscard]] i32 asInt(i32 fallback = 0) const noexcept
        {
            return static_cast<i32>(asNumber(static_cast<f64>(fallback)));
        }
        [[nodiscard]] u32 asUint(u32 fallback = 0) const noexcept
        {
            return static_cast<u32>(asNumber(static_cast<f64>(fallback)));
        }
        [[nodiscard]] const std::string& asString() const
        {
            static const std::string kEmpty;
            return isString() ? std::get<std::string>(m_data) : kEmpty;
        }
        [[nodiscard]] const Array& asArray() const
        {
            static const Array kEmpty;
            return isArray() ? std::get<Array>(m_data) : kEmpty;
        }
        [[nodiscard]] const Object& asObject() const
        {
            static const Object kEmpty;
            return isObject() ? std::get<Object>(m_data) : kEmpty;
        }

        [[nodiscard]] bool contains(std::string_view key) const noexcept
        {
            if (!isObject()) return false;
            return std::get<Object>(m_data).contains(key);
        }

        [[nodiscard]] const JsonValue& operator[](std::string_view key) const noexcept
        {
            static const JsonValue kNull;
            if (!isObject()) return kNull;
            const auto& obj = std::get<Object>(m_data);
            const auto it = obj.find(key);
            return (it != obj.end()) ? it->second : kNull;
        }

        [[nodiscard]] const JsonValue& operator[](usize index) const noexcept
        {
            static const JsonValue kNull;
            if (!isArray()) return kNull;
            const auto& arr = std::get<Array>(m_data);
            return (index < arr.size()) ? arr[index] : kNull;
        }

        [[nodiscard]] usize size() const noexcept
        {
            if (isArray()) return std::get<Array>(m_data).size();
            if (isObject()) return std::get<Object>(m_data).size();
            return 0;
        }

        static Result<JsonValue> parse(std::string_view text);

    private:
        Storage m_data;
    };
}
