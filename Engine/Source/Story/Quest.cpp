// T24.3: reading .achquest files.
#include <Acheron/Story/Quest.h>
#include <Acheron/Script/Expression.h>
#include <Acheron/Script/TextLines.h>
#include <algorithm>
#include <charconv>
#include <filesystem>
#include <format>

namespace acheron::story
{
    using namespace script::lines;

    namespace
    {
        constexpr usize kMaxStages = 1000;
        bool factName(std::string_view s) { return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return letter(c) || c == '.' || c == '-'; }); }

        struct Reader
        {
            Quest quest;
            struct Open { u32 stage, way; std::string to; u32 line; };  // way == kInvalidIndex: Stage::next
            std::vector<Open> open;
            std::vector<bool> then;  // of each stage: it says itself what comes next
            std::string error;

            bool no(std::string why) { error = std::move(why); return false; }

            // The word at the start, if it is this one; `text` then begins behind it.
            static bool take(std::string_view& text, std::string_view word)
            {
                if (!text.starts_with(word) || (text.size() > word.size() && letter(text[word.size()]))) return false;
                text = trim(text.substr(word.size()));
                return true;
            }

            bool quoted(std::string_view& text, std::string& out)
            {
                if (text.empty() || text[0] != '"') return no(std::format("'{}': here belongs a text in \"\"", text));
                out.clear();
                for (usize i = 1; i < text.size(); ++i)
                {
                    if (text[i] == '"') { text = trim(text.substr(i + 1)); return true; }
                    if (text[i] == '\\' && i + 1 < text.size()) { ++i; out += text[i] == 'n' ? '\n' : text[i]; continue; }
                    out += text[i];
                }
                return no("a \" is missing");
            }
            bool atEnd(std::string_view text) { return text.empty() || no(std::format("'{}' does not belong here", text)); }

            bool expression(std::string_view text, FactExpr& out)
            {
                text = trim(text);
                if (text.empty()) return no("a condition or value is missing");
                std::string inside;
                out.facts = script::Expression::names(text, &inside);
                std::vector<std::string> inputs;
                for (usize i = 0; i < out.facts.size(); ++i) inputs.push_back(std::format("in{}_", i));
                const auto code = script::Expression::compile(inside, inputs, error);
                if (!code) return no(std::format("'{}': {}", text, error));
                out.calls = script::Expression::calls(*code);
                out.code  = std::make_shared<script::Expression>(code);
                out.text  = text;
                return true;
            }

            bool goal(std::string_view text, bool optional, u32 number)
            {
                Goal& g = quest.stages.back().goals.emplace_back();
                g.optional = optional;
                g.line     = number;
                if (!quoted(text, g.text)) return false;
                if (take(text, "when")) return expression(text, g.when);
                if (!take(text, "count")) return no("after its text a goal goes on with 'when condition' or 'count number of 3'");
                usize of = std::string_view::npos;  // the last one
                (void)scan(text, [&](usize i) { if (text.substr(i).starts_with("of") && i > 0 && !letter(text[i - 1]) && (i + 2 == text.size() || !letter(text[i + 2]))) of = i; return false; });
                if (of == std::string_view::npos) return no("'count' needs to know how many: count coins of 10");
                const std::string_view many = trim(text.substr(of + 2));
                const auto [end, bad] = std::from_chars(many.data(), many.data() + many.size(), g.of);
                if (bad != std::errc{} || end != many.data() + many.size() || !(g.of > 0.0 && g.of < 1e12)) return no(std::format("'{}': after 'of' belongs a number above 0", many));
                return expression(text.substr(0, of), g.when);
            }

            bool line(std::string_view text, u32 number)
            {
                text = withoutComment(text);
                const bool inside = !text.empty() && (text[0] == ' ' || text[0] == '\t');
                text = trim(text);
                if (text.empty()) return true;
                if (!inside)
                {
                    const usize colon = scan(text, [&](usize i) { return text[i] == ':'; });
                    if (colon == std::string_view::npos)
                    {
                        if (!quest.stages.empty()) return no(std::format("'{}': a stage begins with 'name:'; what belongs to it is indented", text));
                        if (take(text, "title")) return quoted(text, quest.title) && atEnd(text);
                        if (take(text, "about")) return quoted(text, quest.about) && atEnd(text);
                        if (take(text, "repeats")) { quest.repeats = true; return atEnd(text); }
                        if (take(text, "starts")) return take(text, "when") ? expression(text, quest.starts) : no("write it as 'starts when condition'");
                        return no(std::format("'{}': before the first stage belong title, about, starts when and repeats; a stage begins with 'name:'", text));
                    }
                    const std::string_view name = trim(text.substr(0, colon));
                    if (name.empty() || !std::all_of(name.begin(), name.end(), [](char c) { return letter(c) || c == ' '; })) return no(std::format("'{}' cannot be the name of a stage", name));
                    if (quest.find(name) != kInvalidIndex) return no(std::format("there are two stages '{}'", name));
                    if (quest.stages.size() >= kMaxStages) return no("that is too many stages");
                    Stage& s = quest.stages.emplace_back();
                    then.push_back(false);
                    s.name = name;
                    s.line = number;
                    text = trim(text.substr(colon + 1));
                    return text.empty() || (quoted(text, s.text) && atEnd(text));
                }
                if (quest.stages.empty()) return no("the first stage is missing: 'begin:'");
                Stage& s = quest.stages.back();
                const u32 at = static_cast<u32>(quest.stages.size() - 1);
                if (take(text, "sets"))
                {
                    for (const std::string_view one : split(text))
                    {
                        const usize eq = one.find('=');
                        const std::string_view fact = trim(one.substr(0, eq));
                        if (eq == std::string_view::npos || !factName(fact)) return no(std::format("'{}': write it as 'fact = value'", one));
                        if (fact.starts_with("quest.")) return no("the stages of quests are not set like this; use 'then' or 'if ... ->'");
                        Stage::Effect& e = s.sets.emplace_back();
                        e.fact = fact;
                        if (!expression(one.substr(eq + 1), e.value)) return false;
                    }
                    return true;
                }
                if (s.ends()) return no(std::format("'{}' is an end: only 'sets' belongs here", s.name));
                if (take(text, "goal")) return goal(text, false, number);
                if (take(text, "optional")) return goal(text, true, number);
                if (take(text, "then"))
                {
                    if (then[at]) return no("'then' is there twice");
                    if (text.empty()) return no("after 'then' belongs a stage, or 'done' or 'failed'");
                    then[at] = true;
                    open.push_back({ at, kInvalidIndex, std::string(text), number });
                    return true;
                }
                if (take(text, "if"))
                {
                    const usize arrow = scan(text, [&](usize i) { return text.substr(i).starts_with("->"); });
                    if (arrow == std::string_view::npos) return no("'->' and a stage are missing");
                    Stage::Way& w = s.ways.emplace_back();
                    w.line = number;
                    open.push_back({ at, static_cast<u32>(s.ways.size() - 1), std::string(trim(text.substr(arrow + 2))), number });
                    return expression(text.substr(0, arrow), w.when);
                }
                return no(std::format("'{}': a stage is made of goal, optional, sets, if and then", text));
            }
        };
    }

    u32 Quest::find(std::string_view stage) const noexcept
    {
        for (u32 i = 0; i < stages.size(); ++i) if (stages[i].name == stage) return i;
        return kInvalidIndex;
    }

    std::shared_ptr<const Quest> readQuest(std::string_view text, std::string_view path, std::string& error)
    {
        Reader r;
        r.quest.path = path;
        r.quest.name = std::filesystem::path(path).stem().string();
        if (!each(text, [&](std::string_view l, u32 n) { if (r.line(l, n)) return true; error = std::format("Line {}: {}", n, r.error); return false; })) return nullptr;
        Quest& q = r.quest;
        if (q.stages.empty() || q.stages[0].ends()) { error = "Line 1: there are no stages before the end"; return nullptr; }
        if (q.title.empty()) q.title = q.name;
        const usize own = q.stages.size();
        for (const std::string_view end : { kDone, kFailed })
            if (q.find(end) == kInvalidIndex) q.stages.emplace_back().name = end;
        for (const Reader::Open& o : r.open)
        {
            const u32 to = q.find(o.to);
            if (to == kInvalidIndex) { error = std::format("Line {}: there is no stage '{}'", o.line, o.to); return nullptr; }
            (o.way == kInvalidIndex ? q.stages[o.stage].next : q.stages[o.stage].ways[o.way].to) = to;
        }
        // Reached goals lead to the stage below, and from the last one to the end.
        for (u32 i = 0; i < own; ++i)
        {
            Stage& s = q.stages[i];
            const bool aims = std::any_of(s.goals.begin(), s.goals.end(), [](const Goal& g) { return !g.optional; });
            if (!s.ends() && !r.then[i] && aims) s.next = i + 1 < own && q.stages[i + 1].name != kFailed ? i + 1 : q.find(kDone);
        }
        return std::make_shared<const Quest>(std::move(q));
    }

    std::string questTemplate(std::string_view name)
    {
        return std::format(R"(// The quest {0}. It begins with beginQuest("{0}") in a script or graph, or by itself with 'starts when condition'.
// Its stages follow each other: when all goals of one are reached, the next begins. Conditions ask the facts of the game, which
// scripts change with setFact("key.gold", true) and addFact("coins", 5). A fact nobody has set counts as 0.
//     goal "text" when condition          has to be true
//     goal "text" count coins of 10       has to be this many
//     optional "text" when condition      is shown, but not needed
//     sets fact = value, other = value    when the stage begins
//     if condition -> stage               goes there at any time
//     then stage                          instead of the next one
// The ends are called 'done' and 'failed'. The stage it is in is a fact too: quest.{0}
title "{0}"
about "What it is about."

begin: "What the player should do first."
    goal "Do this" when {1}.first

go on: "And then."
    goal "Collect three things" count {1}.things of 3

done: "It is over."
    sets {1}.reward = true
)", name, [&] { std::string s(name); if (!s.empty()) s[0] = static_cast<char>(std::tolower(static_cast<unsigned char>(s[0]))); std::erase_if(s, [](char c) { return !letter(c); }); return s.empty() || std::isdigit(static_cast<unsigned char>(s[0])) ? "my" + s : s; }());
    }
}
