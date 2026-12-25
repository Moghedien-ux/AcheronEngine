// T24.2: reading .achplan files and thinking them through.
#include <Acheron/Mind/Mind.h>
#include <Acheron/Script/Expression.h>
#include <Acheron/Script/TextLines.h>
#include <algorithm>
#include <cctype>
#include <format>

namespace acheron::mind
{
    using script::Value;
    using namespace script::lines;

    namespace
    {
        constexpr u32 kMaxLooks = 2000, kMaxSteps = 64, kMaxDepth = 200;
        constexpr std::string_view kClauses[] = { "needs", "while", "sets", "uses", "rests", "finishes" };

        struct Reader
        {
            Plan plan;
            struct Open { u32 task, method; std::vector<std::string> steps; u32 line; };
            std::vector<Open> open;
            std::string error;

            u32 nameOf(std::string_view n)
            {
                const auto it = std::find(plan.names.begin(), plan.names.end(), n);
                if (it != plan.names.end()) return static_cast<u32>(it - plan.names.begin());
                plan.names.emplace_back(n);
                return static_cast<u32>(plan.names.size() - 1);
            }

            bool expression(std::string_view text, PlanExpr& out)
            {
                text = trim(text);
                if (text.empty()) { error = "an expression is missing"; return false; }
                const std::vector<std::string> inputs = script::Expression::names(text);
                const auto code = script::Expression::compile(text, inputs, error);
                if (!code) { error = std::format("'{}': {}", text, error); return false; }
                out.code = std::make_shared<script::Expression>(code);
                out.text = text;
                for (const std::string& n : inputs) out.inputs.push_back(nameOf(n));
                return true;
            }

            bool clauses(std::string_view text, PlanTask& t)
            {
                while (!(text = trim(text)).empty())
                {
                    const auto word = [&](usize at) -> std::string_view {
                        if (at > 0 && letter(text[at - 1])) return {};
                        for (const std::string_view k : kClauses) if (text.substr(at).starts_with(k) && (at + k.size() == text.size() || !letter(text[at + k.size()]))) return k;
                        return {};
                    };
                    const std::string_view key = word(0);
                    if (key.empty()) { error = std::format("'{}': after the call come needs, while, sets, uses turn, rests or finishes", text); return false; }
                    const usize end = scan(text, [&](usize i) { return !word(i).empty(); }, key.size());
                    const std::string_view value = trim(text.substr(key.size(), end == std::string_view::npos ? end : end - key.size()));
                    text = end == std::string_view::npos ? std::string_view{} : text.substr(end);
                    if (key == "finishes")
                    {
                        if (!value.empty()) { error = "'finishes' stands alone"; return false; }
                        t.finishes = true;
                    }
                    else if (key == "uses")
                    {
                        if (value != "turn") { error = "only 'uses turn' is known"; return false; }
                        t.usesTurn = plan.usesTurns = true;
                    }
                    else if (key == "sets")
                    {
                        for (const std::string_view one : split(value))
                        {
                            const usize eq = one.find('=');
                            const std::string_view name = eq == std::string_view::npos ? one : trim(one.substr(0, eq));
                            if (eq == std::string_view::npos || name.empty() || !std::all_of(name.begin(), name.end(), letter)) { error = std::format("'{}': write it as 'name = value'", one); return false; }
                            PlanTask::Effect e;
                            e.name = nameOf(name);
                            if (!expression(one.substr(eq + 1), e.value)) return false;
                            t.sets.push_back(std::move(e));
                        }
                    }
                    else
                    {
                        PlanExpr& e = key == "needs" ? t.needs : (key == "while" ? t.holds : t.rests);
                        if (e.code) { error = std::format("'{}' is there twice", key); return false; }
                        if (!expression(value, e)) return false;
                    }
                }
                return true;
            }

            bool call(std::string_view text, PlanTask& t)
            {
                const usize bracket = text.find('(');
                const std::string_view name = trim(text.substr(0, bracket));
                if (bracket == std::string_view::npos || name.empty() || !std::all_of(name.begin(), name.end(), letter)) { error = std::format("'{}': here belongs a function with brackets, like 'goTo(place)'", text); return false; }
                const usize close = scan(text, [&](usize i) { return text[i] == ')'; }, bracket + 1);
                if (close == std::string_view::npos) { error = "a ')' is missing"; return false; }
                t.function = name;
                if (const std::string_view args = trim(text.substr(bracket + 1, close - bracket - 1)); !args.empty())
                    for (const std::string_view a : split(args)) if (!expression(a, t.args.emplace_back())) return false;
                if (t.args.size() > 4) { error = "a task passes on four values at most"; return false; }
                return clauses(text.substr(close + 1), t);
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
                    const std::string_view name = trim(text.substr(0, colon));
                    if (colon == std::string_view::npos || name.empty() || !std::all_of(name.begin(), name.end(), [](char c) { return letter(c) || c == ' '; })) { error = std::format("'{}': a task begins with 'name:'", text); return false; }
                    if (std::any_of(plan.tasks.begin(), plan.tasks.end(), [&](const PlanTask& t) { return t.name == name; })) { error = std::format("there are two tasks '{}'", name); return false; }
                    PlanTask& t = plan.tasks.emplace_back();
                    t.name = name;
                    t.line = number;
                    const std::string_view rest = trim(text.substr(colon + 1));
                    return rest.empty() || call(rest, t);
                }
                if (plan.tasks.empty()) { error = "the first line names a task: 'live:'"; return false; }
                PlanTask& t = plan.tasks.back();
                const bool other = text.starts_with("else") && (text.size() == 4 || !letter(text[4]));
                if (!other && !(text.starts_with("when") && (text.size() == 4 || !letter(text[4]))))
                {
                    if (!t.methods.empty()) { error = std::format("'{}': here belongs 'when ... -> ...' or 'else -> ...'", text); return false; }
                    return t.function.empty() ? call(text, t) : clauses(text, t);
                }
                if (!t.function.empty()) { error = std::format("'{}' calls {}(), so it has no 'when' or 'else'", t.name, t.function); return false; }
                if (!t.methods.empty() && t.methods.back().always) { error = "nothing after 'else' can happen"; return false; }
                const usize arrow = scan(text, [&](usize i) { return text.substr(i).starts_with("->"); });
                if (arrow == std::string_view::npos) { error = "'->' and the tasks to do are missing"; return false; }
                PlanTask::Method& m = t.methods.emplace_back();
                m.always = other;
                m.line   = number;
                const std::string_view condition = trim(text.substr(4, arrow - 4));
                if (other && !condition.empty()) { error = "'else' has no condition"; return false; }
                if (!other && !expression(condition, m.when)) return false;
                Open o{ static_cast<u32>(plan.tasks.size() - 1), static_cast<u32>(t.methods.size() - 1), {}, number };
                for (const std::string_view s : split(text.substr(arrow + 2)))
                {
                    if (s.empty()) { error = "a task is missing"; return false; }
                    o.steps.emplace_back(s);
                }
                open.push_back(std::move(o));
                return true;
            }
        };

        struct Thinker
        {
            const Plan& plan;
            const std::function<bool(u32)>& ready;
            const std::function<bool(const PlanExpr&, std::span<const Value>, Value&)>& ask;
            Thought& out;
            bool explain;
            u32 looks{ 0 };
            struct Open { u32 task, depth; };

            bool holds(const PlanExpr& e, std::span<const Value> state)
            {
                Value v;
                return !e.code || (ask(e, state, v) && v.truthy());
            }
            u32 note(u32 depth, std::string text, bool taken)
            {
                if (!explain) return 0;
                out.lines.push_back({ depth, std::move(text), taken ? Thought::Line::Kind::Taken : Thought::Line::Kind::No });
                return static_cast<u32>(out.lines.size() - 1);
            }

            bool solve(std::vector<Open> open, std::vector<Value>& state, u32 depth)
            {
                if (open.empty()) return true;
                if (++looks > kMaxLooks || out.steps.size() >= kMaxSteps || depth > kMaxDepth) { out.tooLong = true; return false; }
                const Open now = open.back();
                open.pop_back();
                const PlanTask& t = plan.tasks[now.task];
                const usize steps = out.steps.size(), way = out.way.size();
                if (!t.methods.empty())
                {
                    for (u32 i = 0; i < t.methods.size(); ++i)
                    {
                        const PlanTask::Method& m = t.methods[i];
                        const bool fits = m.always || holds(m.when, state);
                        const u32 line = note(now.depth, m.always ? std::format("{}: else", t.name) : std::format("{}: {}", t.name, m.when.text), fits);
                        if (!fits) continue;
                        std::vector<Open> next = open;
                        for (usize s = m.steps.size(); s-- > 0;) next.push_back({ m.steps[s], now.depth + 1 });
                        std::vector<Value> after = state;
                        out.way.push_back(i);
                        const std::string before = out.why;
                        out.why += (out.why.empty() ? "" : " > ") + (m.always ? "else" : m.when.text);
                        if (solve(std::move(next), after, depth + 1)) return true;
                        if (out.tooLong) return false;
                        if (explain) out.lines[line].kind = Thought::Line::Kind::No;
                        out.why = before;
                        out.way.resize(way);
                    }
                    return false;
                }
                const char* no = !ready(now.task) ? "rests" : (t.usesTurn && !state[5].truthy() ? "not its turn" : (!holds(t.needs, state) ? "what it needs is not there" : nullptr));
                const u32 line = note(now.depth, no ? std::format("{}: {}", t.name, no) : t.name, !no);
                if (no) return false;
                std::vector<Value> after = state;
                for (const PlanTask::Effect& e : t.sets) if (Value v; ask(e.value, after, v)) after[e.name] = v;
                out.steps.push_back(now.task);
                if (solve(std::move(open), after, depth + 1)) return true;
                if (explain && !out.tooLong) out.lines[line].kind = Thought::Line::Kind::No;
                out.steps.resize(steps);
                return false;
            }
        };
        static_assert(kBuiltin[5] == "turn");
    }

    std::string planTemplate(std::string_view name)
    {
        return std::format(R"(// What {} does. It starts with the first task; of its lines the first one that fits is taken, so the most important comes first.
//     task:
//         when a condition  -> first task, second task
//         else              -> another task
// Other tasks call a function of the script or graph of the entity: it may wait, and it fails when it returns false.
//     strike: strike(2)  needs distance < 3  uses turn  finishes  rests 1.5
//         needs a condition    or it is not chosen
//         while a condition    it ends when that is no longer true
//         sets name = value    what will be different afterwards, for the tasks that follow
//         uses turn            only while its group lets it attack
//         finishes             nothing interrupts it
//         rests seconds        not again before that
// Known by itself: enemy, sees, distance (m), unseen (s), noise, turn, group (how many). Also variables of the script and know("name", value).
live:
    when enemy  -> watch
    else        -> rest

watch:  wait(0.5)
rest:   nothing()
)", name);
    }

    std::shared_ptr<const Plan> readPlan(std::string_view text, std::string& error)
    {
        Reader r;
        for (const std::string_view n : kBuiltin) r.plan.names.emplace_back(n);
        if (!each(text, [&](std::string_view l, u32 n) { if (r.line(l, n)) return true; error = std::format("Line {}: {}", n, r.error); return false; })) return nullptr;
        if (r.plan.tasks.empty()) { error = "Line 1: there are no tasks"; return nullptr; }
        for (const Reader::Open& o : r.open)
            for (const std::string& s : o.steps)
            {
                const auto it = std::find_if(r.plan.tasks.begin(), r.plan.tasks.end(), [&](const PlanTask& t) { return t.name == s; });
                if (it == r.plan.tasks.end()) { error = std::format("Line {}: there is no task '{}'", o.line, s); return nullptr; }
                r.plan.tasks[o.task].methods[o.method].steps.push_back(static_cast<u32>(it - r.plan.tasks.begin()));
            }
        for (const PlanTask& t : r.plan.tasks)
            if (t.methods.empty() && t.function.empty()) { error = std::format("Line {}: '{}' does nothing", t.line, t.name); return nullptr; }
        return std::make_shared<const Plan>(std::move(r.plan));
    }

    void think(const Plan& plan, std::span<const Value> state, const std::function<bool(u32)>& ready, const std::function<bool(const PlanExpr&, std::span<const Value>, Value&)>& ask, Thought& out, bool explain)
    {
        out.steps.clear();
        out.way.clear();
        out.why.clear();
        out.lines.clear();
        out.tooLong = false;
        Thinker t{ plan, ready, ask, out, explain };
        std::vector<Value> start(state.begin(), state.end());
        if (!t.solve({ { 0, 0 } }, start, 0)) { out.steps.clear(); out.way.clear(); out.why.clear(); }
    }
}
