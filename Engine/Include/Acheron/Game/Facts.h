#pragma once
// The facts of a game (T21.7): "quest.bridge.done" = true, "coins" = 12. One place for what the world remembers. Scripts, graphs,
// quests and saved games read and write it by name; it lives on when the level changes. Docs/Gameplay/Phase21.md, section T21.7.
#include <Acheron/Core/Json.h>
#include <Acheron/Core/Types.h>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace acheron::game
{
    using FactValue = std::variant<bool, f64, std::string>;
    [[nodiscard]] JsonValue factToJson(const FactValue& v);
    [[nodiscard]] FactValue factFromJson(const JsonValue& json);
    [[nodiscard]] std::string factToString(const FactValue& v);

    class Facts
    {
    public:
        struct Fact
        {
            FactValue value{ false };
            FactValue start{ false };  // in a new game
            std::string note;          // of the project's list
            bool declared{ false };    // it is in that list
        };
        using List = std::map<std::string, Fact, std::less<>>;  // sorted, so that everything of a quest is together

        [[nodiscard]] const FactValue* find(std::string_view name) const;
        [[nodiscard]] f64 number(std::string_view name, f64 fallback = 0.0) const;  // yes = 1; a text: fallback
        [[nodiscard]] bool truthy(std::string_view name) const;                     // false for what is not there, 0 and ""
        void set(std::string_view name, FactValue value);  // tells `changed` when it is another value
        f64 add(std::string_view name, f64 by);
        void erase(std::string_view name);  // a declared one goes back to its start

        // The project's list: [ { "name", "value", "note" } ]. Values that are there already stay.
        void declare(const JsonValue& list);
        [[nodiscard]] JsonValue declared() const;
        void restart();  // a new game

        // What differs from a new game. Names that begin with "temp." are never saved.
        [[nodiscard]] JsonValue save() const;
        void load(const JsonValue& saved);  // a new game, then these; `changed` hears nothing

        [[nodiscard]] const List& all() const noexcept { return m_facts; }
        // Counts changes, so a reader can keep a pointer and look again only when something changed (T24.4).
        [[nodiscard]] u64 revision() const noexcept { return m_revision; }
        // The names of what changed after that revision (T24.3). False: too long ago, or everything did (another game was loaded).
        template <typename Fn>
        [[nodiscard]] bool changedSince(u64 revision, Fn&& fn) const
        {
            if (revision < m_allChanged || revision > m_revision || m_revision - revision > kRecent) return false;
            for (u64 r = revision + 1; r <= m_revision; ++r) fn(m_recent[r % kRecent]);
            return true;
        }
        std::function<void(const std::string&, const FactValue&)> changed;

    private:
        static constexpr u64 kRecent = 256;
        void note(std::string_view name) { m_recent[++m_revision % kRecent] = name; }
        List m_facts;
        u64 m_revision{ 0 }, m_allChanged{ 0 };
        std::vector<std::string> m_recent = std::vector<std::string>(kRecent);  // by revision
    };

    // "quest.*" fits everything that begins with "quest."
    [[nodiscard]] bool factMatches(std::string_view pattern, std::string_view name) noexcept;
}
