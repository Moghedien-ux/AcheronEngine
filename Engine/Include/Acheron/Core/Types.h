#pragma once

#include <cstdint>
#include <cstddef>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace acheron
{
    using i8    = std::int8_t;
    using i16   = std::int16_t;
    using i32   = std::int32_t;
    using i64   = std::int64_t;
    using u8    = std::uint8_t;
    using u16   = std::uint16_t;
    using u32   = std::uint32_t;
    using u64   = std::uint64_t;
    using f32   = float;
    using f64   = double;
    using usize = std::size_t;

    constexpr u32 kFramesInFlight = 3;
    constexpr u32 kInvalidIndex   = 0xFFFFFFFFu;

    struct Point2i
    {
        i32 x{ 0 };
        i32 y{ 0 };
        constexpr bool operator==(const Point2i&) const = default;
    };

    struct Extent2u
    {
        u32 width{ 0 };
        u32 height{ 0 };
        constexpr bool operator==(const Extent2u&) const = default;
        [[nodiscard]] constexpr f32 aspect() const noexcept
        {
            return height > 0 ? static_cast<f32>(width) / static_cast<f32>(height) : 1.0f;
        }
    };

    template <typename Tag>
    struct Handle
    {
        u32 index{ kInvalidIndex };
        u32 generation{ 0 };

        [[nodiscard]] constexpr bool isValid() const noexcept { return index != kInvalidIndex; }
        constexpr explicit operator bool() const noexcept { return isValid(); }
        constexpr bool operator==(const Handle&) const = default;
    };

    struct MeshTag {};
    struct MaterialTag {};
    struct TextureTag {};

    using MeshHandle     = Handle<MeshTag>;
    using MaterialHandle = Handle<MaterialTag>;
    using TextureHandle  = Handle<TextureTag>;

    class NonCopyable
    {
    protected:
        NonCopyable() = default;
        ~NonCopyable() = default;
        NonCopyable(const NonCopyable&) = delete;
        NonCopyable& operator=(const NonCopyable&) = delete;
        NonCopyable(NonCopyable&&) noexcept = default;
        NonCopyable& operator=(NonCopyable&&) noexcept = default;
    };

    class EngineException : public std::runtime_error
    {
    public:
        using std::runtime_error::runtime_error;
    };

    template <typename T>
    using Result = std::expected<T, std::string>;

    [[nodiscard]] constexpr u64 alignUp(u64 value, u64 alignment) noexcept
    {
        return (value + (alignment - 1)) & ~(alignment - 1);
    }

    [[nodiscard]] constexpr u32 alignUp32(u32 value, u32 alignment) noexcept
    {
        return (value + (alignment - 1)) & ~(alignment - 1);
    }
}
