#include <Acheron/Script/Expression.h>
#include "ScriptVm.h"
#include <Acheron/Script/TextLines.h>
#include <Acheron/World/Scene.h>
#include <algorithm>
#include <format>

namespace acheron::script
{
    struct Expression::Code
    {
        std::shared_ptr<const Program> program;
        std::vector<std::string> inputs;
        u32 function{ 0 };
        bool calls{ false };
    };

    struct Expression::State
    {
        std::shared_ptr<const Code> code;
        ScriptInstance instance;
        std::vector<Value*> inputs;
        explicit State(std::shared_ptr<const Code> c) : code(std::move(c)), instance(code->program, ecs::kNullEntity) {}
    };

    std::shared_ptr<const Expression::Code> Expression::compile(std::string_view text, std::span<const std::string> inputs, std::string& error)
    {
        // It has to stay one expression inside of the function around it.
        bool quoted = false;
        i32 open = 0;
        for (usize i = 0; i < text.size(); ++i)
        {
            const char c = text[i];
            if (quoted) { if (c == '\\') ++i; else if (c == '"') quoted = false; continue; }
            if (c == '"') quoted = true;
            else if (c == '(') ++open;
            else if (c == ')' && --open < 0) { error = "there is a ')' too much"; return nullptr; }
            else if (c == '{' || c == '}' || c == ';' || c == '#') { error = std::format("'{}' does not belong in an expression", c); return nullptr; }
            else if (c == '/' && i + 1 < text.size() && (text[i + 1] == '/' || text[i + 1] == '*')) { error = "no comments in an expression"; return nullptr; }
        }
        if (quoted || open != 0) { error = quoted ? "a \" is missing" : "a ')' is missing"; return nullptr; }

        auto code = std::make_shared<Code>();
        std::string source;
        for (const std::string& name : inputs) source += std::format("var {} = nil\n", name);
        source += std::format("fn value() {{ return ({}) }}", text);
        code->program = compileProgram({ { "", &source } }, nullptr, error);
        if (!code->program)
        {
            if (const auto at = error.find(": "); at != std::string::npos && error.find("ine ") < at) error.erase(0, at + 2);  // its line means nothing here
            return nullptr;
        }
        const auto f = code->program->functions.find("value");
        if (f == code->program->functions.end()) { error = "not an expression"; return nullptr; }
        code->function = f->second;
        code->inputs.assign(inputs.begin(), inputs.end());
        for (const Code* c = code.get(); const script::Code& part : c->program->codes)
            for (const Instr& i : part.code)
            {
                if (i.op == Op::Wait || i.op == Op::Send || i.op == Op::Spawn) { error = "an expression cannot wait or send"; return nullptr; }
                code->calls = code->calls || i.op == Op::Native || i.op == Op::Method || i.op == Op::GetField || i.op == Op::GetMember;
            }
        return code;
    }

    std::vector<std::string> Expression::names(std::string_view text, std::string* dotted)
    {
        using lines::letter;
        std::vector<std::string> found;
        bool quoted = false;
        for (usize i = 0; i < text.size();)
        {
            const char c = text[i];
            usize end = i + 1;
            if (quoted)
            {
                if (c == '\\' && end < text.size()) ++end;
                else if (c == '"') quoted = false;
            }
            else if (c == '"') quoted = true;
            else if (letter(c))
            {
                const auto word = [&](usize at) { while (at < text.size() && letter(text[at])) ++at; return at; };
                end = word(i);
                const std::string_view first = text.substr(i, end - i);
                const bool digit = std::isdigit(static_cast<unsigned char>(c)) != 0;
                if (dotted && !digit) while (end + 1 < text.size() && text[end] == '.' && letter(text[end + 1])) end = word(end + 1);
                usize next = end, before = i;
                while (next < text.size() && text[next] == ' ') ++next;
                while (before > 0 && text[before - 1] == ' ') --before;
                const bool call = next < text.size() && text[next] == '(', member = before > 0 && text[before - 1] == '.';
                if (!digit && !call && !member && first != "true" && first != "false" && first != "nil" && first != "self" && first != "pi")
                {
                    const std::string name(text.substr(i, end - i));
                    auto it = std::find(found.begin(), found.end(), name);
                    if (it == found.end()) it = found.insert(found.end(), name);
                    if (dotted) *dotted += std::format("in{}_", it - found.begin());
                    i = end;
                    continue;
                }
            }
            if (dotted) *dotted += text.substr(i, end - i);
            i = end;
        }
        return found;
    }

    bool Expression::calls(const Code& code) noexcept { return code.calls; }

    Expression::Expression(std::shared_ptr<const Code> code) : m(std::make_unique<State>(std::move(code)))
    {
        for (const std::string& name : m->code->inputs) m->inputs.push_back(m->instance.variable(name));
    }
    Expression::~Expression() = default;

    void Expression::set(u32 input, const Value& value) { if (input < m->inputs.size() && m->inputs[input]) *m->inputs[input] = value; }

    bool Expression::evaluate(const Around& around, Value& result)
    {
        static world::Scene nowhere;  // functions about entities find none
        ScriptHost host{ around.scene ? around.scene : &nowhere, around.assets, nullptr, around.input, around.entities, around.time, nullptr };
        host.quiet = true;
        m->instance.clearError();
        m->instance.rename(around.self);
        return m->instance.run(host, m->code->function, {}, ecs::kNullEntity, &result);
    }
    std::string Expression::error() const
    {
        const std::string& e = m->instance.error();  // "Line 3: ...": of the text around it, which nobody knows
        const usize at = e.find(": ");
        return at == std::string::npos ? e : e.substr(at + 2);
    }
}
