#include "ScriptAst.h"
#include <Acheron/Script/LogicGraph.h>
#include <algorithm>
#include <cctype>
#include <format>
#include <optional>
#include <unordered_map>

namespace acheron::script
{
    namespace
    {
        struct Token { Tok kind{ Tok::Eof }; std::string text; f64 number{ 0.0 }; u32 line{ 1 }; bool lineStart{ false }; };

        bool tokenize(const std::string& src, std::vector<Token>& out, std::string& err)
        {
            static const std::unordered_map<std::string_view, Tok> kWords{
                { "var", Tok::Var }, { "fn", Tok::Fn }, { "if", Tok::If }, { "else", Tok::Else }, { "while", Tok::While }, { "for", Tok::For },
                { "return", Tok::Return }, { "true", Tok::True }, { "false", Tok::False }, { "nil", Tok::Nil }, { "in", Tok::In },
                { "break", Tok::Break }, { "continue", Tok::Continue } };
            struct Sign { std::string_view text; Tok kind; };
            static constexpr Sign kSigns[] = {  // longer ones first
                { "==", Tok::Eq }, { "!=", Tok::Neq }, { "<=", Tok::Le }, { ">=", Tok::Ge }, { "&&", Tok::And }, { "||", Tok::Or },
                { "+=", Tok::PlusAssign }, { "-=", Tok::MinusAssign }, { "*=", Tok::StarAssign }, { "/=", Tok::SlashAssign },
                { "(", Tok::LParen }, { ")", Tok::RParen }, { "{", Tok::LBrace }, { "}", Tok::RBrace }, { "[", Tok::LBracket }, { "]", Tok::RBracket },
                { ",", Tok::Comma }, { ";", Tok::Semicolon }, { ".", Tok::Dot }, { ":", Tok::Colon }, { "?", Tok::Question }, { "+", Tok::Plus },
                { "-", Tok::Minus }, { "*", Tok::Star }, { "/", Tok::Slash }, { "%", Tok::Percent }, { "!", Tok::Bang }, { "=", Tok::Assign },
                { "<", Tok::Lt }, { ">", Tok::Gt } };
            const auto digit = [](char c) { return std::isdigit(static_cast<u8>(c)) != 0; };
            u32 line = 1;
            bool lineStart = true;
            const usize n = src.size();
            const auto add = [&](Tok k, std::string text, f64 number = 0.0) { out.push_back({ k, std::move(text), number, line, lineStart }); lineStart = false; };
            for (usize i = 0; i < n;)
            {
                const char c = src[i];
                if (c == '\n') { ++line; ++i; lineStart = true; continue; }
                if (c == ' ' || c == '\t' || c == '\r') { ++i; continue; }
                if (src.compare(i, 2, "//") == 0) { while (i < n && src[i] != '\n') ++i; continue; }
                if (src.compare(i, 2, "/*") == 0)
                {
                    const usize end = src.find("*/", i + 2);
                    if (end == std::string::npos) { err = std::format("Line {}: a comment is not closed", line); return false; }
                    line += static_cast<u32>(std::count(src.begin() + static_cast<std::ptrdiff_t>(i), src.begin() + static_cast<std::ptrdiff_t>(end), '\n'));
                    i = end + 2;
                    continue;
                }
                if (digit(c) || (c == '.' && i + 1 < n && digit(src[i + 1])))
                {
                    char* end = nullptr;
                    const f64 v = std::strtod(src.c_str() + i, &end);
                    const usize length = static_cast<usize>(end - (src.c_str() + i));
                    add(Tok::Number, src.substr(i, length), v);
                    i += length;
                    continue;
                }
                if (std::isalpha(static_cast<u8>(c)) || c == '_')
                {
                    const usize start = i;
                    while (i < n && (std::isalnum(static_cast<u8>(src[i])) || src[i] == '_')) ++i;
                    const std::string id = src.substr(start, i - start);
                    const auto w = kWords.find(id);
                    add(w == kWords.end() ? Tok::Ident : w->second, id);
                    continue;
                }
                if (c == '"' || c == '\'')
                {
                    std::string s;
                    for (++i; i < n && src[i] != c && src[i] != '\n'; ++i)
                    {
                        if (src[i] != '\\' || i + 1 >= n) { s.push_back(src[i]); continue; }
                        ++i;
                        s.push_back(src[i] == 'n' ? '\n' : (src[i] == 't' ? '\t' : src[i]));
                    }
                    if (i >= n || src[i] != c) { err = std::format("Line {}: a string is not closed", line); return false; }
                    ++i;
                    add(Tok::String, std::move(s));
                    continue;
                }
                const Sign* sign = std::find_if(std::begin(kSigns), std::end(kSigns), [&](const Sign& s) { return src.compare(i, s.text.size(), s.text) == 0; });
                if (sign == std::end(kSigns)) { err = std::format("Line {}: unexpected character '{}'", line, c); return false; }
                add(sign->kind, std::string(sign->text));
                i += sign->text.size();
            }
            add(Tok::Eof, "the end");
            return true;
        }

        // The words property, on, override, wait, until, after, every, send, super are names everywhere else.
        class Parser
        {
        public:
            Parser(const std::vector<Token>& tokens, Script& out) : m_tokens(tokens), m_out(out) {}

            bool run(std::string& error)
            {
                while (!check(Tok::Eof) && topLevel()) {}
                error = m_error;
                return m_error.empty();
            }

            ExprPtr one(std::string& error)
            {
                ExprPtr e = expression();
                if (e && !check(Tok::Eof)) e = fail(std::format("'{}' is not expected here", peek().text));
                error = m_error;
                return e;
            }

        private:
            static constexpr u32 kMaxNesting = 200;
            struct Nest { u32& depth; explicit Nest(u32& d) : depth(d) { ++depth; } ~Nest() { --depth; } };

            const Token& peek(usize ahead = 0) const { return m_tokens[(std::min)(m_pos + ahead, m_tokens.size() - 1)]; }
            const Token& prev() const { return m_tokens[m_pos ? m_pos - 1 : 0]; }
            bool check(Tok k) const { return peek().kind == k; }
            bool match(Tok k) { if (!check(k)) return false; ++m_pos; return true; }
            bool isWord(const char* w, usize ahead = 0) const { return peek(ahead).kind == Tok::Ident && peek(ahead).text == w; }
            void seconds() { if (isWord("s") && !peek().lineStart) ++m_pos; }  // "wait 2 s": the unit may be written
            bool matchWord(const char* w) { if (!isWord(w)) return false; ++m_pos; return true; }
            std::nullptr_t fail(const std::string& what)
            {
                if (m_error.empty()) m_error = std::format("Line {}: {}", peek().line, what);
                return nullptr;
            }
            bool expect(Tok k, const char* what)
            {
                if (match(k)) return true;
                fail(std::format("expected {} instead of '{}'", what, peek().text));
                return false;
            }
            bool tooDeep()
            {
                if (m_depth <= kMaxNesting) return false;
                fail(std::format("nesting deeper than {} levels", kMaxNesting));
                return true;
            }
            ExprPtr make(Expr::Kind kind) const { auto e = std::make_unique<Expr>(); e->kind = kind; e->line = prev().line; return e; }
            StmtPtr makeStmt(Stmt::Kind kind) const { auto s = std::make_unique<Stmt>(); s->kind = kind; s->line = prev().line; return s; }

            // ---- outside of functions ----
            bool topLevel()
            {
                if (isWord("property") && peek(1).kind == Tok::Ident) { ++m_pos; m_out.lenient = false; return property(); }
                const bool replaces = isWord("override") && isWord("on", 1);
                if (replaces || (isWord("on") && peek(1).kind == Tok::Ident && peek(2).kind == Tok::LParen))
                {
                    m_pos += replaces ? 2 : 1;
                    m_out.lenient = false;
                    return function(true, replaces);
                }
                if (match(Tok::Fn)) return function(false, false);
                if (match(Tok::Var))
                {
                    StmtPtr s = variable();
                    if (!s) return false;
                    m_out.variables.push_back({ s->name, s->line });
                    m_out.setup.push_back(std::move(s));
                    return true;
                }
                StmtPtr s = statement();
                if (!s) return false;
                m_out.setup.push_back(std::move(s));
                return true;
            }

            bool function(bool isEvent, bool isOverride)
            {
                Function f;
                f.isEvent    = isEvent;
                f.isOverride = isOverride;
                f.line       = prev().line;
                if (!expect(Tok::Ident, isEvent ? "the name of an event" : "a function name")) return false;
                f.name = prev().text;
                if (!expect(Tok::LParen, "'('")) return false;
                if (!check(Tok::RParen))
                {
                    do
                    {
                        if (!expect(Tok::Ident, "a parameter name")) return false;
                        f.params.push_back(prev().text);
                    } while (match(Tok::Comma));
                }
                if (!expect(Tok::RParen, "')'") || !expect(Tok::LBrace, "'{'")) return false;
                f.body = blockRest();
                if (!f.body) return false;
                for (const Function& o : m_out.functions)
                    if (o.name == f.name && o.isEvent == f.isEvent) { fail(std::format("'{}' exists already in line {}", f.name, o.line)); return false; }
                m_out.functions.push_back(std::move(f));
                return true;
            }

            std::optional<JsonValue> constant(const Expr& e)
            {
                switch (e.kind)
                {
                    case Expr::Kind::Literal:
                        if (e.literal.kind() == ValueKind::Bool) return JsonValue(e.literal.boolean());
                        if (e.literal.kind() == ValueKind::Number) return JsonValue(e.literal.number());
                        if (e.literal.kind() == ValueKind::String) return JsonValue(e.literal.string());
                        return JsonValue(nullptr);
                    case Expr::Kind::Unary:
                        if (const auto v = e.op == Tok::Minus ? constant(*e.rhs) : std::nullopt; v && v->isNumber()) return JsonValue(-v->asNumber());
                        return std::nullopt;
                    case Expr::Kind::List:
                    case Expr::Kind::Call:
                    {
                        if (e.kind == Expr::Kind::Call && (e.name != "vec3" || e.args.size() != 3)) return std::nullopt;
                        JsonValue::Array a;
                        for (const ExprPtr& x : e.args)
                        {
                            auto v = constant(*x);
                            if (!v) return std::nullopt;
                            a.push_back(std::move(*v));
                        }
                        return JsonValue(std::move(a));
                    }
                    default: return std::nullopt;
                }
            }

            bool property()
            {
                static constexpr const char* kTypes[] = { "Bool", "Int", "Float", "Vec3", "Color", "Rotation", "Position", "String", "Entity", "Enum", "Asset" };
                JsonValue::Object p;
                if (!expect(Tok::Ident, "a property name")) return false;
                const std::string name = prev().text;
                p["name"] = name;
                std::string type;
                if (match(Tok::Colon))
                {
                    if (!expect(Tok::Ident, "a type")) return false;
                    type = prev().text;
                    if (std::none_of(std::begin(kTypes), std::end(kTypes), [&](const char* t) { return type == t; }))
                    {
                        fail(std::format("there is no property type '{}'", type));
                        return false;
                    }
                    if (type == "Enum" || type == "Asset")  // Enum(Closed, Open), Asset(Mesh)
                    {
                        if (!expect(Tok::LParen, "'('")) return false;
                        JsonValue::Array names;
                        do
                        {
                            if (!expect(Tok::Ident, "a name")) return false;
                            names.push_back(JsonValue(prev().text));
                        } while (match(Tok::Comma));
                        if (!expect(Tok::RParen, "')'")) return false;
                        if (type == "Asset") p["asset"] = names[0];
                        else p["enum"] = JsonValue(std::move(names));
                    }
                    if (match(Tok::LBracket)) { if (!expect(Tok::RBracket, "']'")) return false; p["array"] = true; }
                }
                if (match(Tok::Assign))
                {
                    const ExprPtr e = parseOr();
                    if (!e) return false;
                    const auto v = constant(*e);
                    if (!v) { fail(std::format("the default of '{}' must be a fixed value", name)); return false; }
                    if (type.empty()) type = v->isBool() ? "Bool" : (v->isNumber() ? "Float" : (v->isString() ? "String" : (e->kind == Expr::Kind::Call ? "Vec3" : "")));
                    p["default"] = *v;
                }
                if (type.empty()) { fail(std::format("the property '{}' needs a type, like ': Float'", name)); return false; }
                p["type"] = type;
                if (check(Tok::LParen) && !peek().lineStart)
                {
                    ++m_pos;
                    do
                    {
                        if (!expect(Tok::Ident, "min, max, label or tooltip")) return false;
                        const std::string key = prev().text;
                        const bool text = key == "label" || key == "tooltip";
                        if (!text && key != "min" && key != "max") { fail(std::format("a property has no '{}'", key)); return false; }
                        const bool negative = !text && match(Tok::Minus);
                        if (!expect(text ? Tok::String : Tok::Number, text ? "a text" : "a number")) return false;
                        p[key] = text ? JsonValue(prev().text) : JsonValue(negative ? -prev().number : prev().number);
                    } while (match(Tok::Comma));
                    if (!expect(Tok::RParen, "')'")) return false;
                }
                (void)match(Tok::Semicolon);
                m_out.properties.push_back(JsonValue(std::move(p)));
                return true;
            }

            // ---- statements ----
            StmtPtr blockRest()  // after the '{'
            {
                Nest nest(m_depth);
                if (tooDeep()) return nullptr;
                StmtPtr s = makeStmt(Stmt::Kind::Block);
                while (!check(Tok::RBrace) && !check(Tok::Eof))
                {
                    if (match(Tok::Semicolon)) continue;  // after a closing brace
                    StmtPtr inner = statement();
                    if (!inner) return nullptr;
                    s->block.push_back(std::move(inner));
                }
                if (!expect(Tok::RBrace, "'}'")) return nullptr;
                return s;
            }

            StmtPtr variable()
            {
                StmtPtr s = makeStmt(Stmt::Kind::Var);
                if (!expect(Tok::Ident, "a variable name")) return nullptr;
                s->name = prev().text;
                if (match(Tok::Assign) && !(s->expr = expression())) return nullptr;
                (void)match(Tok::Semicolon);
                return s;
            }

            StmtPtr condition(Stmt::Kind kind)
            {
                StmtPtr s = makeStmt(kind);
                if (!expect(Tok::LParen, "'('") || !(s->expr = expression()) || !expect(Tok::RParen, "')'") || !(s->body = statement())) return nullptr;
                return s;
            }

            // Starts of the statements that are no reserved words: only when what follows cannot continue a name.
            bool startsValue(usize ahead) const
            {
                if (peek(ahead).lineStart) return false;
                switch (peek(ahead).kind)
                {
                    case Tok::Ident: case Tok::Number: case Tok::String: case Tok::Minus: case Tok::Bang: case Tok::LParen: return true;
                    default: return false;
                }
            }

            StmtPtr statement()
            {
                Nest nest(m_depth);
                if (tooDeep()) return nullptr;
                if (match(Tok::LBrace)) return blockRest();
                if (match(Tok::Var)) return variable();
                if (match(Tok::If))
                {
                    StmtPtr s = condition(Stmt::Kind::If);
                    if (s && match(Tok::Else) && !(s->otherwise = statement())) return nullptr;
                    return s;
                }
                if (match(Tok::While)) return condition(Stmt::Kind::While);
                if (match(Tok::For)) return forLoop();
                if (match(Tok::Break)) { StmtPtr s = makeStmt(Stmt::Kind::Break); (void)match(Tok::Semicolon); return s; }
                if (match(Tok::Continue)) { StmtPtr s = makeStmt(Stmt::Kind::Continue); (void)match(Tok::Semicolon); return s; }
                if (match(Tok::Return))
                {
                    StmtPtr s = makeStmt(Stmt::Kind::Return);
                    if (!check(Tok::Semicolon) && !check(Tok::RBrace) && !peek().lineStart && !(s->expr = expression())) return nullptr;
                    (void)match(Tok::Semicolon);
                    return s;
                }
                if (isWord("wait") && (startsValue(1) || peek(1).lineStart || peek(1).kind == Tok::Semicolon || peek(1).kind == Tok::RBrace))
                {
                    ++m_pos;
                    StmtPtr s = makeStmt(Stmt::Kind::Wait);
                    if (isWord("until") && startsValue(1)) { ++m_pos; s->kind = Stmt::Kind::WaitUntil; }
                    if ((s->kind == Stmt::Kind::WaitUntil || startsValue(0)) && !(s->expr = expression())) return nullptr;
                    if (s->kind == Stmt::Kind::Wait) seconds();
                    (void)match(Tok::Semicolon);
                    return s;
                }
                if ((isWord("after") || isWord("every")) && startsValue(1) && peek(1).kind != Tok::LParen)
                {
                    ++m_pos;
                    StmtPtr s = makeStmt(prev().text == "after" ? Stmt::Kind::After : Stmt::Kind::Every);
                    if (!(s->expr = expression())) return nullptr;
                    seconds();
                    if (!expect(Tok::LBrace, "'{'") || !(s->body = blockRest())) return nullptr;
                    return s;
                }
                if (isWord("send") && peek(1).kind == Tok::Ident && !peek(1).lineStart)
                {
                    ++m_pos;
                    StmtPtr s = makeStmt(Stmt::Kind::Send);
                    ExprPtr call = parsePostfix();
                    if (!call) return nullptr;
                    if ((call->kind != Expr::Kind::Call && call->kind != Expr::Kind::CallMember) || (call->kind == Expr::Kind::CallMember && !call->lhs))
                        return fail("a message looks like a call: send door.open(1)");
                    s->name   = call->name;
                    s->args   = std::move(call->args);
                    s->target = std::move(call->lhs);
                    if (matchWord("after"))
                    {
                        if (!(s->expr = expression())) return nullptr;
                        seconds();
                    }
                    (void)match(Tok::Semicolon);
                    return s;
                }
                if (isWord("say") && startsValue(1) && peek(1).kind != Tok::LParen)  // T24.3
                {
                    ++m_pos;
                    const u32 line = prev().line;
                    ExprPtr who = speaker(), text = expression(), voice, time;
                    if (!text) return nullptr;
                    if (isWord("voice") && !peek().lineStart) { ++m_pos; if (!(voice = expression())) return nullptr; }
                    if (check(Tok::For) && !peek().lineStart) { ++m_pos; if (!(time = expression())) return nullptr; seconds(); }
                    (void)match(Tok::Semicolon);
                    return sayStatement(line, std::move(who), std::move(text), std::move(voice), std::move(time));
                }
                if (isWord("choice") && !peek(1).lineStart && (peek(1).kind == Tok::LBrace || (startsValue(1) && peek(1).kind != Tok::LParen)))
                {
                    ++m_pos;
                    const u32 line = prev().line;
                    ExprPtr who = speaker(), question;
                    if (!check(Tok::LBrace) && !(question = expression())) return nullptr;
                    if (!expect(Tok::LBrace, "'{' and the answers")) return nullptr;
                    std::vector<Answer> answers;
                    while (!check(Tok::RBrace) && !check(Tok::Eof))
                    {
                        Answer& a = answers.emplace_back();
                        if (!(a.text = expression())) return nullptr;
                        if (match(Tok::If) && !(a.open = expression())) return nullptr;
                        if (!expect(Tok::LBrace, "'{': what happens after this answer") || !(a.body = blockRest())) return nullptr;
                    }
                    if (!expect(Tok::RBrace, "'}'")) return nullptr;
                    if (answers.empty()) return fail("a choice needs answers: \"Yes\" { ... }");
                    return choiceStatement(line, std::move(who), std::move(question), std::move(answers));
                }
                if (check(Tok::Fn)) return fail("a function cannot stand inside of another one");
                StmtPtr s = makeStmt(Stmt::Kind::Expr);
                s->line = peek().line;
                if (!(s->expr = expression())) return nullptr;
                (void)match(Tok::Semicolon);
                return s;
            }

            // "npc:" or "\"A voice\":" before what is said; null: the entity itself.
            ExprPtr speaker()
            {
                if ((!check(Tok::Ident) && !check(Tok::String)) || peek(1).kind != Tok::Colon) return nullptr;
                ExprPtr e = parsePostfix();
                (void)match(Tok::Colon);
                return e;
            }

            StmtPtr forLoop()
            {
                StmtPtr s = makeStmt(Stmt::Kind::For);
                if (!expect(Tok::LParen, "'('")) return nullptr;
                const usize name = check(Tok::Var) ? 1 : 0;
                if (peek(name).kind == Tok::Ident && peek(name + 1).kind == Tok::In)
                {
                    s->kind = Stmt::Kind::ForIn;
                    s->name = peek(name).text;
                    m_pos += name + 2;
                    if (!(s->expr = expression()) || !expect(Tok::RParen, "')'") || !(s->body = statement())) return nullptr;
                    return s;
                }
                if (match(Tok::Var)) { if (!(s->init = variable())) return nullptr; }
                else if (!match(Tok::Semicolon))
                {
                    s->init = makeStmt(Stmt::Kind::Expr);
                    if (!(s->init->expr = expression()) || !expect(Tok::Semicolon, "';'")) return nullptr;
                }
                if (!check(Tok::Semicolon) && !(s->expr = expression())) return nullptr;
                if (!expect(Tok::Semicolon, "';'")) return nullptr;
                if (!check(Tok::RParen) && !(s->step = expression())) return nullptr;
                if (!expect(Tok::RParen, "')'") || !(s->body = statement())) return nullptr;
                return s;
            }

            // ---- expressions ----
            ExprPtr expression()
            {
                Nest nest(m_depth);
                if (tooDeep()) return nullptr;
                ExprPtr left = parseOr();
                if (!left) return nullptr;
                if (match(Tok::Question))
                {
                    ExprPtr e = make(Expr::Kind::Choose);
                    e->cond = std::move(left);
                    if (!(e->lhs = expression()) || !expect(Tok::Colon, "':'") || !(e->rhs = expression())) return nullptr;
                    return e;
                }
                if (check(Tok::Assign) || check(Tok::PlusAssign) || check(Tok::MinusAssign) || check(Tok::StarAssign) || check(Tok::SlashAssign))
                {
                    if (left->kind != Expr::Kind::Name && left->kind != Expr::Kind::Member && left->kind != Expr::Kind::Index) return fail("nothing can be assigned to this");
                    ++m_pos;
                    ExprPtr e = make(Expr::Kind::Assign);
                    e->op  = prev().kind;
                    e->lhs = std::move(left);
                    if (!(e->rhs = expression())) return nullptr;
                    return e;
                }
                return left;
            }

            ExprPtr binary(ExprPtr (Parser::*next)(), std::initializer_list<Tok> ops)
            {
                ExprPtr l = (this->*next)();
                while (l && std::find(ops.begin(), ops.end(), peek().kind) != ops.end())
                {
                    ++m_pos;
                    ExprPtr e = make(Expr::Kind::Binary);
                    e->op  = prev().kind;
                    e->lhs = std::move(l);
                    if (!(e->rhs = (this->*next)())) return nullptr;
                    l = std::move(e);
                }
                return l;
            }
            ExprPtr parseOr()  { return binary(&Parser::parseAnd, { Tok::Or }); }
            ExprPtr parseAnd() { return binary(&Parser::parseEq, { Tok::And }); }
            ExprPtr parseEq()  { return binary(&Parser::parseCmp, { Tok::Eq, Tok::Neq }); }
            ExprPtr parseCmp() { return binary(&Parser::parseAdd, { Tok::Lt, Tok::Le, Tok::Gt, Tok::Ge }); }
            ExprPtr parseAdd() { return binary(&Parser::parseMul, { Tok::Plus, Tok::Minus }); }
            ExprPtr parseMul() { return binary(&Parser::parseUnary, { Tok::Star, Tok::Slash, Tok::Percent }); }

            ExprPtr parseUnary()
            {
                Nest nest(m_depth);
                if (tooDeep()) return nullptr;
                if (!match(Tok::Minus) && !match(Tok::Bang)) return parsePostfix();
                ExprPtr e = make(Expr::Kind::Unary);
                e->op = prev().kind;
                if (!(e->rhs = parseUnary())) return nullptr;
                return e;
            }

            bool arguments(std::vector<ExprPtr>& out)  // after the '('
            {
                if (match(Tok::RParen)) return true;
                do
                {
                    ExprPtr a = expression();
                    if (!a) return false;
                    out.push_back(std::move(a));
                } while (match(Tok::Comma));
                return expect(Tok::RParen, "')'");
            }

            ExprPtr parsePostfix()
            {
                ExprPtr e = parsePrimary();
                while (e)
                {
                    if (check(Tok::LParen) && !peek().lineStart && (e->kind == Expr::Kind::Name || e->kind == Expr::Kind::Member))
                    {
                        ++m_pos;
                        if (e->kind == Expr::Kind::Name) e->kind = e->name == "super" ? Expr::Kind::CallSuper : Expr::Kind::Call;
                        else
                        {
                            e->kind = Expr::Kind::CallMember;
                            if (e->lhs->kind == Expr::Kind::Name && e->lhs->name == "super") e->lhs.reset();
                        }
                        if (!arguments(e->args)) return nullptr;
                    }
                    else if (match(Tok::Dot))
                    {
                        if (!expect(Tok::Ident, "a name after '.'")) return nullptr;
                        ExprPtr m = make(Expr::Kind::Member);
                        m->name = prev().text;
                        m->lhs  = std::move(e);
                        e = std::move(m);
                    }
                    else if (check(Tok::LBracket) && !peek().lineStart)
                    {
                        ++m_pos;
                        ExprPtr x = make(Expr::Kind::Index);
                        x->lhs = std::move(e);
                        if (!(x->rhs = expression()) || !expect(Tok::RBracket, "']'")) return nullptr;
                        e = std::move(x);
                    }
                    else break;
                }
                return e;
            }

            ExprPtr literal(Value v) { ExprPtr e = make(Expr::Kind::Literal); e->literal = std::move(v); return e; }

            ExprPtr parsePrimary()
            {
                if (match(Tok::Number)) return literal(prev().number);
                if (match(Tok::String)) return literal(prev().text);
                if (match(Tok::True)) return literal(true);
                if (match(Tok::False)) return literal(false);
                if (match(Tok::Nil)) return literal({});
                if (match(Tok::Ident)) { ExprPtr e = make(Expr::Kind::Name); e->name = prev().text; return e; }
                if (match(Tok::LBracket))
                {
                    ExprPtr e = make(Expr::Kind::List);
                    if (match(Tok::RBracket)) return e;
                    do
                    {
                        ExprPtr a = expression();
                        if (!a) return nullptr;
                        e->args.push_back(std::move(a));
                    } while (match(Tok::Comma));
                    if (!expect(Tok::RBracket, "']'")) return nullptr;
                    return e;
                }
                if (match(Tok::LParen))
                {
                    ExprPtr e = expression();
                    if (!e || !expect(Tok::RParen, "')'")) return nullptr;
                    return e;
                }
                return fail(std::format("'{}' is not expected here", peek().text));
            }

            const std::vector<Token>& m_tokens;
            Script& m_out;
            usize m_pos{ 0 };
            u32 m_depth{ 0 };
            std::string m_error;
        };
    }

    // ---- what say and choice stand for (T24.3) ----
    namespace
    {
        // A space in it: no name of the player's own.
        constexpr const char* kSaid = "say text";
        constexpr const char* kGiven = "choice answer";
        ExprPtr part(Expr::Kind kind, u32 line, std::string name = {}) { auto e = std::make_unique<Expr>(); e->kind = kind; e->line = line; e->name = std::move(name); return e; }
        ExprPtr fixed(u32 line, Value v) { ExprPtr e = part(Expr::Kind::Literal, line); e->literal = std::move(v); return e; }
        StmtPtr step(Stmt::Kind kind, u32 line) { auto s = std::make_unique<Stmt>(); s->kind = kind; s->line = line; return s; }
    }

    StmtPtr sayStatement(u32 line, ExprPtr speaker, ExprPtr text, ExprPtr voice, ExprPtr seconds)
    {
        StmtPtr all = step(Stmt::Kind::Block, line), said = step(Stmt::Kind::Var, line), wait = step(Stmt::Kind::WaitUntil, line);
        said->name = kSaid;
        said->expr = std::move(text);
        wait->expr = part(Expr::Kind::Call, line, "lineOver");
        auto& args = wait->expr->args;
        args.push_back(speaker ? std::move(speaker) : fixed(line, {}));
        args.push_back(part(Expr::Kind::Name, line, kSaid));
        args.push_back(voice ? std::move(voice) : fixed(line, {}));
        args.push_back(seconds ? std::move(seconds) : fixed(line, 0.0));
        all->block.push_back(std::move(said));
        all->block.push_back(std::move(wait));
        return all;
    }

    StmtPtr choiceStatement(u32 line, ExprPtr speaker, ExprPtr question, std::vector<Answer> answers)
    {
        StmtPtr all = step(Stmt::Kind::Block, line), given = step(Stmt::Kind::Var, line), wait = step(Stmt::Kind::WaitUntil, line);
        given->name = kGiven;
        ExprPtr ask = part(Expr::Kind::Call, line, "answerOf"), texts = part(Expr::Kind::List, line), open = part(Expr::Kind::List, line);
        for (Answer& a : answers)
        {
            texts->args.push_back(std::move(a.text));
            open->args.push_back(a.open ? std::move(a.open) : fixed(line, true));
        }
        ask->args.push_back(speaker ? std::move(speaker) : fixed(line, {}));
        ask->args.push_back(question ? std::move(question) : fixed(line, {}));
        ask->args.push_back(std::move(texts));
        ask->args.push_back(std::move(open));
        ExprPtr take = part(Expr::Kind::Assign, line);
        take->op  = Tok::Assign;
        take->lhs = part(Expr::Kind::Name, line, kGiven);
        take->rhs = std::move(ask);
        wait->expr = part(Expr::Kind::Binary, line);
        wait->expr->op  = Tok::Neq;
        wait->expr->lhs = std::move(take);
        wait->expr->rhs = fixed(line, {});
        StmtPtr ways;
        for (usize i = answers.size(); i-- > 0;)
        {
            StmtPtr s = step(Stmt::Kind::If, line);
            s->expr = part(Expr::Kind::Binary, line);
            s->expr->op  = Tok::Eq;
            s->expr->lhs = part(Expr::Kind::Name, line, kGiven);
            s->expr->rhs = fixed(line, static_cast<f64>(i));
            s->body      = std::move(answers[i].body);
            s->otherwise = std::move(ways);
            ways = std::move(s);
        }
        all->block.push_back(std::move(given));
        all->block.push_back(std::move(wait));
        all->block.push_back(std::move(ways));
        return all;
    }

    bool parseScript(const std::string& source, Script& out, std::string& error)
    {
        if (isGraphSource(source))
        {
            LogicGraph g;
            return readGraph(source, g, error) && graphToScript(g, out, error);
        }
        std::vector<Token> tokens;
        if (!tokenize(source, tokens, error)) return false;
        return Parser(tokens, out).run(error);
    }

    bool parseExpression(const std::string& source, ExprPtr& out, std::string& error)
    {
        std::vector<Token> tokens;
        Script none;
        if (tokenize(source, tokens, error)) out = Parser(tokens, none).one(error);
        if (const usize at = error.find(": "); error.starts_with("Line ") && at != std::string::npos) error = error.substr(at + 2);
        return out != nullptr;
    }
}
