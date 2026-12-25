#pragma once

#include <Acheron/Core/Types.h>
#include <functional>

namespace acheron::ecs
{
    struct EntityId
    {
        u32 index{ kInvalidIndex };
        u32 generation{ 0 };

        [[nodiscard]] constexpr bool isValid() const noexcept { return index != kInvalidIndex; }
        constexpr explicit operator bool() const noexcept { return isValid(); }
        constexpr bool operator==(const EntityId&) const = default;

        [[nodiscard]] constexpr u64 pack() const noexcept
        {
            return (static_cast<u64>(generation) << 32) | static_cast<u64>(index);
        }

        [[nodiscard]] static constexpr EntityId unpack(u64 packed) noexcept
        {
            return { static_cast<u32>(packed & 0xFFFFFFFFull), static_cast<u32>(packed >> 32) };
        }
    };

    inline constexpr EntityId kNullEntity{ kInvalidIndex, 0 };
}

namespace std
{
    template <>
    struct hash<acheron::ecs::EntityId>
    {
        std::size_t operator()(const acheron::ecs::EntityId& e) const noexcept
        {
            return std::hash<acheron::u64>{}(e.pack());
        }
    };
}
