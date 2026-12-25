#include <Acheron/Platform/InputMap.h>
#include <Acheron/Platform/AppWindow.h>
#include <Acheron/Core/JsonWriter.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <format>

namespace acheron::platform
{
    namespace
    {
        bool codeActive(const InputState& in, i32 code, bool justPressed) noexcept
        {
            if (code <= 0) return false;
            if (code < 256) return (justPressed ? in.keyPressed : in.keyDown)[static_cast<usize>(code)];
            if (code < 512) return code < 259 && (justPressed ? in.mousePressed : in.mouseDown)[static_cast<usize>(code - 256)];
            return (((justPressed ? in.pad.pressed : in.pad.down) >> (code - 512)) & 1u) != 0;
        }

        JsonValue listToJson(const std::vector<std::string>& keys)
        {
            JsonValue::Array out;
            for (const std::string& k : keys) out.emplace_back(k);
            return JsonValue(std::move(out));
        }
        std::vector<std::string> listFromJson(const JsonValue& json)
        {
            std::vector<std::string> out;
            for (const JsonValue& k : json.asArray()) if (inputCode(k.asString()) != 0) out.push_back(k.asString());
            return out;
        }

        InputAction button(const char* name, const char* label, std::vector<std::string> keys)
        {
            InputAction a;
            a.name    = name;
            a.label   = label;
            a.keys[0] = std::move(keys);
            return a;
        }
    }

    const InputAction* InputMap::find(std::string_view name) const noexcept
    {
        for (const InputAction& a : m_actions) if (a.name == name) return &a;
        return nullptr;
    }

    bool InputMap::set(InputAction action, std::string* error)
    {
        std::string wrong;
        if (action.name.size() < 2) wrong = "the name of an action has at least two characters";
        else if (inputCode(action.name) != 0) wrong = std::format("'{}' is the name of a key", action.name);
        else if (action.name.find_first_of("| ") != std::string::npos) wrong = "the name of an action has no blanks and no |";
        if (!wrong.empty()) { if (error) *error = wrong; return false; }
        if (action.label.empty()) action.label = action.name;
        const auto it = std::find_if(m_actions.begin(), m_actions.end(), [&](const InputAction& a) { return a.name == action.name; });
        if (it != m_actions.end()) *it = std::move(action);
        else m_actions.push_back(std::move(action));
        compile();
        return true;
    }

    void InputMap::remove(std::string_view name)
    {
        std::erase_if(m_actions, [&](const InputAction& a) { return a.name == name; });
        compile();
    }

    void InputMap::compile()
    {
        m_codes.assign(m_actions.size(), {});
        for (usize i = 0; i < m_actions.size(); ++i)
            for (usize w = 0; w < 4; ++w)
                for (const std::string& k : m_actions[i].keys[w]) m_codes[i].of[w].push_back(inputCode(k));
    }

    bool InputMap::held(const InputState& in, std::string_view name, bool justPressed) const noexcept
    {
        for (usize i = 0; i < m_actions.size(); ++i)
        {
            if (m_actions[i].name != name) continue;
            if (in.given) { const auto& l = justPressed ? in.given->pressed : in.given->held; return i < l.size() && l[i] != 0; }  // T25.8
            for (const std::vector<i32>& list : m_codes[i].of) for (const i32 c : list) if (codeActive(in, c, justPressed)) return true;
            return false;
        }
        return false;
    }

    bool InputMap::heldKey(const GivenActions& given, i32 code, bool justPressed) const noexcept
    {
        const auto& list = justPressed ? given.pressed : given.held;
        for (usize i = 0; i < m_codes.size() && i < list.size(); ++i)
            if (list[i]) for (const std::vector<i32>& l : m_codes[i].of) if (std::find(l.begin(), l.end(), code) != l.end()) return true;
        return false;
    }

    Vec2 InputMap::value(const InputState& in, std::string_view name) const noexcept
    {
        for (usize i = 0; i < m_actions.size(); ++i)
        {
            const InputAction& a = m_actions[i];
            if (a.name != name) continue;
            if (in.given) return i < in.given->way.size() ? in.given->way[i] : Vec2{};
            const auto way = [&](usize w) { for (const i32 c : m_codes[i].of[w]) if (codeActive(in, c, false)) return 1.0f; return 0.0f; };
            Vec2 v{ way(3) - way(2), way(0) - way(1) };
            if (a.padStick == "left")       { v.x += in.pad.leftX;  v.y += in.pad.leftY; }
            else if (a.padStick == "right") { v.x += in.pad.rightX; v.y += in.pad.rightY; }
            const f32 length = std::sqrt(v.x * v.x + v.y * v.y);
            return length > 1.0f ? Vec2{ v.x / length, v.y / length } : v;
        }
        return {};
    }

    std::string InputMap::prompt(std::string_view name, bool pad) const
    {
        const InputAction* a = find(name);
        if (!a) return {};
        if (a->stick && pad) return a->padStick == "left" ? "Left Stick" : (a->padStick == "right" ? "Right Stick" : "");
        std::string out;
        for (const auto& list : a->keys)
            for (const std::string& k : list)
            {
                if (isPadKey(k) != pad) continue;
                out += (out.empty() ? "" : " ") + keyLabel(k);
                break;  // the first of each direction
            }
        return out;
    }

    std::vector<std::string> InputMap::usersOf(std::string_view key, std::string_view except) const
    {
        std::vector<std::string> out;
        const i32 code = inputCode(key);
        for (usize i = 0; i < m_actions.size(); ++i)
        {
            if (m_actions[i].name == except) continue;
            for (const auto& list : m_codes[i].of) if (std::find(list.begin(), list.end(), code) != list.end()) { out.push_back(m_actions[i].label); break; }
        }
        return out;
    }

    namespace
    {
        JsonValue bindings(const InputAction& a)
        {
            JsonValue::Object o;
            if (!a.stick) o["keys"] = listToJson(a.keys[0]);
            else
            {
                for (usize w = 0; w < 4; ++w) o[kStickWays[w]] = listToJson(a.keys[w]);
                o["padStick"] = a.padStick;
            }
            return JsonValue(std::move(o));
        }
        void readBindings(InputAction& a, const JsonValue& json)
        {
            if (!a.stick) { if (json.contains("keys")) a.keys[0] = listFromJson(json["keys"]); return; }
            for (usize w = 0; w < 4; ++w) if (json.contains(kStickWays[w])) a.keys[w] = listFromJson(json[kStickWays[w]]);
            if (json.contains("padStick")) a.padStick = json["padStick"].asString();
        }
    }

    JsonValue InputMap::toJson() const
    {
        JsonValue::Array out;
        for (const InputAction& a : m_actions)
        {
            JsonValue::Object o = bindings(a).asObject();
            o["name"]  = a.name;
            o["label"] = a.label;
            if (a.stick) o["stick"] = true;
            out.emplace_back(std::move(o));
        }
        return JsonValue(std::move(out));
    }

    bool InputMap::fromJson(const JsonValue& json)
    {
        InputMap read;
        for (const JsonValue& j : json.asArray())
        {
            InputAction a;
            a.name  = j["name"].asString();
            a.label = j["label"].asString();
            a.stick = j["stick"].asBool();
            readBindings(a, j);
            (void)read.set(std::move(a));
        }
        if (read.m_actions.empty()) return false;
        m_actions = std::move(read.m_actions);
        compile();
        return true;
    }

    JsonValue InputMap::difference(const InputMap& project) const
    {
        JsonValue::Object changed;
        for (const InputAction& a : m_actions)
        {
            const InputAction* p = project.find(a.name);
            if (p && p->stick == a.stick && (p->keys != a.keys || p->padStick != a.padStick)) changed[a.name] = bindings(a);
        }
        JsonValue::Object out;
        out["actions"]    = JsonValue(std::move(changed));
        out["mouseSpeed"] = mouseSpeed;
        out["padSpeed"]   = padSpeed;
        out["invertY"]    = invertY;
        return JsonValue(std::move(out));
    }

    void InputMap::apply(const JsonValue& difference)
    {
        for (InputAction& a : m_actions) if (difference["actions"].contains(a.name)) readBindings(a, difference["actions"][a.name]);
        mouseSpeed = std::clamp(difference["mouseSpeed"].asFloat(1.0f), 0.05f, 10.0f);
        padSpeed   = std::clamp(difference["padSpeed"].asFloat(1.0f), 0.05f, 10.0f);
        invertY    = difference["invertY"].asBool();
        compile();
    }

    const InputMap& InputMap::standard()
    {
        static const InputMap map = [] {
            InputMap m;
            InputAction move;
            move.name = move.label = "Move";
            move.stick    = true;
            move.keys     = { std::vector<std::string>{ "W" }, { "S" }, { "A" }, { "D" } };
            move.padStick = "left";
            (void)m.set(std::move(move));
            InputAction look;
            look.name  = "Look";
            look.label = "Look Around";
            look.stick = true;
            look.padStick = "right";
            (void)m.set(std::move(look));
            (void)m.set(button("Jump", "Jump", { "Space", "PadA" }));
            (void)m.set(button("Sprint", "Sprint", { "Shift", "PadLS" }));
            (void)m.set(button("Walk", "Walk Slowly", { "Ctrl" }));
            (void)m.set(button("Interact", "Use", { "E", "PadRB" }));
            (void)m.set(button("Attack", "Attack", { "MouseLeft", "J", "PadX" }));
            (void)m.set(button("HeavyAttack", "Heavy Attack", { "MouseMiddle", "K", "PadY" }));
            (void)m.set(button("Dodge", "Dodge", { "Alt", "C", "PadB" }));
            (void)m.set(button("LockOn", "Look at Opponent", { "Q", "Tab", "PadRS" }));
            (void)m.set(button("Map", "Map", { "M", "PadBack" }));  // T26.15
            (void)m.set(button("QuickSave", "Quick Save", { "F5" }));
            (void)m.set(button("QuickLoad", "Quick Load", { "F9" }));
            (void)m.set(button("Menu", "Menu", { "Escape", "PadStart" }));
            return m;
        }();
        return map;
    }

    bool isPadKey(std::string_view key) noexcept { return inputCode(key) >= 512; }

    std::string keyLabel(std::string_view key)
    {
        static constexpr std::pair<std::string_view, std::string_view> kLabels[] = {
            { "MouseLeft", "Left Mouse" }, { "MouseRight", "Right Mouse" }, { "MouseMiddle", "Middle Mouse" }, { "PadUp", "Pad Up" }, { "PadDown", "Pad Down" },
            { "PadLeft", "Pad Left" }, { "PadRight", "Pad Right" }, { "PadStart", "Start" }, { "PadBack", "Back" }, { "PadLS", "Left Stick Press" }, { "PadRS", "Right Stick Press" } };
        for (const auto& [name, label] : kLabels) if (name == key) return std::string(label);
        if (key.starts_with("Pad")) return std::string(key.substr(3));
        return std::string(key);
    }

    std::string keyPressedNow(const InputState& in)
    {
        for (const std::string_view name : inputNames())
        {
            if (codeActive(in, inputCode(name), true)) return std::string(name);
        }
        return {};
    }

    std::string checkInputMap()
    {
        const InputMap& standard = InputMap::standard();
        InputState in;
        in.map = &standard;
        in.keyDown['W'] = in.keyDown['D'] = in.keyPressed['W'] = true;
        const Vec2 v = standard.value(in, "Move");
        if (std::abs(v.x - 0.7071f) > 1e-3f || std::abs(v.y - 0.7071f) > 1e-3f) return "W and D together are not one step to the front right";
        if (!in.named("Move", false) || in.named("Jump", false) || !in.named("W", true) || in.named("D", true)) return "actions and keys by name";
        in.pad.leftX = -1.0f;
        if (std::abs(standard.value(in, "Move").x) > 1e-3f) return "stick and keys do not add up";

        InputMap player = standard;
        InputAction jump = *player.find("Jump");
        jump.keys[0] = { "F" };
        if (!player.set(jump)) return "an action cannot be changed";
        player.invertY = true;
        const auto stored = JsonValue::parse(json::write(player.difference(standard), false));
        // An update of the game: a new action, and another key for one the player left alone.
        InputMap update = standard;
        InputAction roll = button("Roll", "Roll", { "R" }), sprint = *update.find("Sprint");
        sprint.keys[0] = { "X" };
        if (!update.set(roll) || !update.set(sprint)) return "an action cannot be added";
        if (!stored) return "the player's keys cannot be read back";
        update.apply(*stored);
        in = InputState{};
        in.map = &update;
        in.keyDown['F'] = in.keyDown['X'] = in.keyDown['R'] = true;
        if (!in.named("Jump", false) || !in.named("Sprint", false) || !in.named("Roll", false) || !update.invertY) return "the player's keys after an update";
        in.keyDown['F'] = false;
        in.keyDown[VK_SPACE] = true;
        if (in.named("Jump", false)) return "the old key still works";
        if (InputMap copy; !copy.fromJson(update.toJson()) || copy.actions() != update.actions()) return "a map does not survive its file";
        std::string error;
        if (InputMap copy = standard; copy.set(button("E", "E", {}), &error) || copy.set(button("Space", "", {}), &error) || copy.set(button("a b", "", {}), &error)) return "a key as the name of an action";
        if (standard.prompt("Interact", false) != "E" || standard.prompt("Attack", true) != "X" || standard.prompt("Move", false) != "W S A D" || standard.prompt("Move", true) != "Left Stick") return "prompts";
        if (standard.usersOf("PadX").size() != 1 || !standard.usersOf("PadX", "Attack").empty()) return "who uses a key";
        return {};
    }

    void AutoPlayer::play(const InputMap& map, InputState& out, f32 dt)
    {
        constexpr std::string_view kNot[] = { "Menu", "Pause", "QuickSave", "QuickLoad", "Journal", "Inventory" };
        const std::vector<InputAction>& all = map.actions();
        m_given.map = &map;
        m_given.held.resize(all.size());
        m_given.way.resize(all.size());
        m_given.pressed.assign(all.size(), 0);
        m_next.resize(all.size(), 0.5f);
        for (usize i = 0; i < all.size(); ++i)
        {
            if (std::find(std::begin(kNot), std::end(kNot), all[i].name) != std::end(kNot) || (m_next[i] -= dt) > 0.0f) continue;
            if (all[i].stick)
            {
                const f32 way = chance() * kTwoPi, much = chance() < 0.25f ? 0.0f : 1.0f;
                m_given.way[i] = { std::cos(way) * much, std::sin(way) * much };
                if (all[i].name == "Look") { m_given.way[i].x *= 0.3f; m_given.way[i].y = 0.0f; }
                m_next[i] = 0.4f + chance() * 1.6f;
                continue;
            }
            m_given.pressed[i] = !m_given.held[i];
            m_given.held[i]    = !m_given.held[i];
            m_next[i] = m_given.held[i] ? 0.1f + chance() * 0.3f : 0.5f + chance() * 3.0f;
        }
        out = {};
        out.map   = &map;
        out.given = &m_given;
    }
}
