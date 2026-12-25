#pragma once
// A quest (T24.3): a small text file (.achquest) with stages, goals and the ways between them. All it knows lies in the facts of the
// game, the stage it is in too ("quest.Well" = "find"), so a saved game holds it and scripts can look at it.
// Format and use: Docs/Gameplay/Phase24.md, section T24.3.
#include <Acheron/Core/Types.h>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace acheron::script { class Expression; }

namespace acheron::story
{
    inline constexpr std::string_view kQuestExtension = ".achquest";
    inline constexpr std::string_view kDone = "done", kFailed = "failed";

    // A condition or a number over facts: names in it, "key.gold", are facts. One that is not there counts as 0.
    struct FactExpr
    {
        std::shared_ptr<script::Expression> code;  // null: there is none
        std::vector<std::string> facts;
        std::string text;
        bool calls{ false };                       // functions: it can change without any fact
    };

    struct Goal
    {
        std::string text;
        FactExpr when;          // true, or the number that counts up to `of`
        f64 of{ 0.0 };          // 0: a condition
        bool optional{ false };
        u32 line{ 0 };
    };

    struct Stage
    {
        struct Way { FactExpr when; u32 to{ 0 }; u32 line{ 0 }; };
        struct Effect { std::string fact; FactExpr value; };
        std::string name, text;
        std::vector<Goal> goals;
        std::vector<Way> ways;      // looked at first, from the top
        std::vector<Effect> sets;   // when it begins
        u32 next{ kInvalidIndex };  // when all goals are reached; none: it waits for a way or for setQuest()
        u32 line{ 0 };
        [[nodiscard]] bool ends() const noexcept { return name == kDone || name == kFailed; }
    };

    struct Quest
    {
        std::string path, name;     // name: of its file, "Well"
        std::string title, about;
        FactExpr starts;            // it begins by itself
        bool repeats{ false };      // it can begin again when it is over
        std::vector<Stage> stages;  // the first is where it begins; "done" and "failed" are always there
        [[nodiscard]] u32 find(std::string_view stage) const noexcept;  // kInvalidIndex: there is none
    };

    // Null with "Line n: ..." in `error`.
    [[nodiscard]] std::shared_ptr<const Quest> readQuest(std::string_view text, std::string_view path, std::string& error);
    [[nodiscard]] std::string questTemplate(std::string_view name);  // what a new file starts with
}
