#pragma once
// Input actions (T21.7): the game asks for "Jump", the player decides which key that is. Docs/Gameplay/Phase21.md, section T21.7.
//   * A button is a list of keys, mouse and pad buttons; a stick is four such lists and, if wanted, a stick of the pad.
//   * InputState::named, and with it keyDown and keyPressed of the scripts, knows actions and keys alike.
//   * The project has one map; the player's changes to it are kept apart, so new actions of an update arrive.
#include <Acheron/Core/Json.h>
#include <Acheron/Math/Math.h>
#include <array>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace acheron::platform
{
    struct InputState;

    struct InputAction
    {
        std::string name, label;
        bool stick{ false };
        // A button uses only the first list. A stick: up, down, left, right.
        std::array<std::vector<std::string>, 4> keys;
        std::string padStick;  // "left", "right" or nothing
        bool operator==(const InputAction&) const = default;
    };
    inline constexpr std::array<const char*, 4> kStickWays{ "up", "down", "left", "right" };

    class InputMap;
    // T25.8: what somebody at another computer does, action by action: which keys that takes is decided there.
    struct GivenActions
    {
        const InputMap* map{ nullptr };
        std::vector<u8> held, pressed;  // by the number of the action in the map
        std::vector<Vec2> way;
    };

    class InputMap
    {
    public:
        [[nodiscard]] const std::vector<InputAction>& actions() const noexcept { return m_actions; }
        [[nodiscard]] const InputAction* find(std::string_view name) const noexcept;
        // Replaces one of the same name. False with the reason: a name is at least two characters and no key.
        bool set(InputAction action, std::string* error = nullptr);
        void remove(std::string_view name);

        [[nodiscard]] bool held(const InputState& in, std::string_view name, bool justPressed) const noexcept;  // a stick: any direction
        // T25.8: a key of somebody at another computer: known only when one of the actions has it.
        [[nodiscard]] bool heldKey(const GivenActions& given, i32 code, bool justPressed) const noexcept;
        [[nodiscard]] Vec2 value(const InputState& in, std::string_view name) const noexcept;  // of a stick: right and up, at most 1 long
        // What to show the player: "E", "Left Mouse", "X"; of the pad or of keyboard and mouse. Empty: nothing is set.
        [[nodiscard]] std::string prompt(std::string_view name, bool pad) const;
        [[nodiscard]] std::vector<std::string> usersOf(std::string_view key, std::string_view except = {}) const;  // labels of the actions with this key

        [[nodiscard]] JsonValue toJson() const;
        bool fromJson(const JsonValue& json);  // all of it; false: nothing in there, unchanged
        [[nodiscard]] JsonValue difference(const InputMap& project) const;  // what the player changed
        void apply(const JsonValue& difference);  // unknown actions in it are ignored

        [[nodiscard]] static const InputMap& standard();  // of a project without its own

        // Of the player.
        f32 mouseSpeed{ 1.0f }, padSpeed{ 1.0f };
        bool invertY{ false };

    private:
        void compile();
        struct Codes { std::array<std::vector<i32>, 4> of; };
        std::vector<InputAction> m_actions;
        std::vector<Codes> m_codes;  // the same as numbers, see inputCode()
    };

    [[nodiscard]] std::string keyLabel(std::string_view key);     // "MouseLeft" -> "Left Mouse", "PadX" -> "X"
    [[nodiscard]] bool isPadKey(std::string_view key) noexcept;
    [[nodiscard]] std::string keyPressedNow(const InputState& in);  // for "press the new key"; empty = none
    [[nodiscard]] std::string checkInputMap();                      // self-test, empty = fine

    // T25.8: presses this and that, to try a game without hands. Not the actions that open menus or save.
    class AutoPlayer
    {
    public:
        explicit AutoPlayer(u32 seed = 1) : m_random(seed * 2654435761u + 1u) {}
        void play(const InputMap& map, InputState& out, f32 dt);

    private:
        f32 chance() { m_random ^= m_random << 13; m_random ^= m_random >> 17; m_random ^= m_random << 5; return static_cast<f32>(m_random & 0xFFFFFFu) / 16777216.0f; }
        GivenActions m_given;
        std::vector<f32> m_next;  // seconds until the next change, by action
        u32 m_random;
    };
}
