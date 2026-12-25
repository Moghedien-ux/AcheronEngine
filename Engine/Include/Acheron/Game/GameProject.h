#pragma once
// What is true for the whole game and not for one level (T21.7): Content/Game.achgame, a JSON file; the Studio's Game panel
// edits it, a package carries it.
#include <Acheron/Core/Json.h>
#include <Acheron/Physics/PhysicsRules.h>
#include <Acheron/Platform/InputMap.h>
#include <filesystem>
#include <string>
#include <vector>

namespace acheron::game
{
    struct AddOn { std::string name; std::vector<std::string> levels; };  // T26.14

    struct GameProject
    {
        std::string name{ "Acheron Game" };
        u32 version{ 1 };                 // goes into every save; raise it when old saves need to be treated differently
        bool playerSaves{ true };         // the menu and the quick keys save; false: only the game itself does
        std::string hud{ "Hud" }, menu{ "GameMenu" };  // T24.4: files of Content/Interface; no HUD if it is empty
        std::string language{ "en" };     // T25.10: the one its texts are written in; others in Content/Languages
        std::string start;                // T25.10: the scene the Studio opens with the project
        std::vector<std::string> levels;  // that a package takes along besides the first
        std::vector<std::string> films;   // T26.9: played one after the other before the first level: "Content/Films/Logo.mp4"
        std::vector<AddOn> addOns;        // T26.14: made after the game, each a package of its own; not part of the game
        JsonValue facts{ JsonValue::Array{} };  // [ { "name", "value", "note" } ]
        platform::InputMap input{ platform::InputMap::standard() };
        physics::PhysicsRules physics;    // T25.1: layers and materials

        [[nodiscard]] JsonValue toJson() const;
        void fromJson(const JsonValue& json);  // what is missing keeps its standard value
        bool load(const std::filesystem::path& file);  // false: there is none or it cannot be read; then unchanged
        bool save(const std::filesystem::path& file) const;

    private:
        JsonValue m_other;  // keys this version does not know stay in the file
    };
}
