#pragma once
// Physics of a project (T25.1): the names of the layers, which of them meet, and what things are made of. Kept in Content/Game.json.
#include <Acheron/Core/Json.h>
#include <Acheron/Core/Types.h>
#include <array>
#include <string>
#include <string_view>
#include <vector>

namespace acheron::physics
{
    inline constexpr u32 kLayers = 16;

    struct PhysicsMaterial
    {
        std::string name;
        f32 friction{ 0.55f }, restitution{ 0.2f };
        f32 density{ 700.0f };  // kg per cubic metre, for bodies that have their mass worked out
        bool operator==(const PhysicsMaterial&) const = default;
    };

    struct PhysicsRules
    {
        std::array<std::string, kLayers> layers{ "Default", "Character", "Prop", "Projectile", "Debris" };  // empty: not used
        std::array<u16, kLayers> meets{};  // bit i of meets[k]: k and i touch each other. Always the same both ways
        std::vector<PhysicsMaterial> materials;

        PhysicsRules();  // everything meets, but debris no debris; wood, metal, stone, ...
        void setMeets(u32 a, u32 b, bool meet) noexcept;
        [[nodiscard]] const PhysicsMaterial* find(std::string_view material) const noexcept;
        [[nodiscard]] u32 layer(std::string_view name) const noexcept;  // kLayers: there is none
        [[nodiscard]] JsonValue toJson() const;
        void fromJson(const JsonValue& json);  // what is missing keeps its value
        bool operator==(const PhysicsRules&) const = default;
    };

    // Those of the open project. Set where a project is loaded or edited, between two steps.
    [[nodiscard]] const PhysicsRules& rules() noexcept;
    void setRules(const PhysicsRules& rules);
    [[nodiscard]] u64 rulesRevision() noexcept;
}
