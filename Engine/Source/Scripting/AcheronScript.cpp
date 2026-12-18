#include <Acheron/Scripting/AcheronScript.h>
#include <Acheron/Assets/AssetManager.h>
#include <Acheron/Audio/AudioEngine.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/ECS/Components.h>
#include <Acheron/Platform/Input.h>
#include <Acheron/Scene/Scene.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <iomanip>
#include <sstream>

namespace acheron
{
    std::string ScriptValue::toString() const
    {
        switch (kind)
        {
            case Kind::Null:   return "null";
            case Kind::Bool:   return boolean ? "true" : "false";
            case Kind::String: return text;
            case Kind::Number:
            {
                std::ostringstream ss;
                ss << number;
                return ss.str();
            }
        }
        return {};
    }

    namespace
    {
        enum class TokKind : u8
        {
            Eof = 0,
            Number, String, Ident,
            KwVar, KwFn, KwIf, KwElse, KwWhile, KwReturn, KwTrue, KwFalse,
            LParen, RParen, LBrace, RBrace, Comma, Semi,
            Plus, Minus, Star, Slash, Percent, Bang,
            Assign, Eq, Neq, Lt, Le, Gt, Ge, And, Or
        };

        struct Token
        {
            TokKind kind{ TokKind::Eof };
            std::string text;
            f64 numVal{ 0.0 };
            u32 line{ 1 };
        };

        Result<std::vector<Token>> tokenize(const std::string& src)
        {
            std::vector<Token> out;
            usize i = 0;
            u32 line = 1;
            const usize n = src.size();

            while (i < n)
            {
                const char c = src[i];
                if (c == '\n') { ++line; ++i; continue; }
                if (std::isspace(static_cast<unsigned char>(c))) { ++i; continue; }

                // Line comment //
                if (c == '/' && i + 1 < n && src[i + 1] == '/')
                {
                    while (i < n && src[i] != '\n') ++i;
                    continue;
                }
                // Block comment /* ... */
                if (c == '/' && i + 1 < n && src[i + 1] == '*')
                {
                    i += 2;
                    while (i + 1 < n && !(src[i] == '*' && src[i + 1] == '/'))
                    {
                        if (src[i] == '\n') ++line;
                        ++i;
                    }
                    i = (std::min)(i + 2, n);
                    continue;
                }

                // Number literal
                if (std::isdigit(static_cast<unsigned char>(c)) || (c == '.' && i + 1 < n && std::isdigit(static_cast<unsigned char>(src[i + 1]))))
                {
                    const usize start = i;
                    while (i < n && (std::isdigit(static_cast<unsigned char>(src[i])) || src[i] == '.')) ++i;
                    const std::string sub = src.substr(start, i - start);
                    Token t{ TokKind::Number, sub, std::strtod(sub.c_str(), nullptr), line };
                    out.push_back(std::move(t));
                    continue;
                }

                // String literal
                if (c == '"')
                {
                    ++i;
                    std::string s;
                    while (i < n && src[i] != '"')
                    {
                        if (src[i] == '\\' && i + 1 < n)
                        {
                            ++i;
                            if (src[i] == 'n') s.push_back('\n');
                            else if (src[i] == 't') s.push_back('\t');
                            else s.push_back(src[i]);
                        }
                        else
                        {
                            if (src[i] == '\n') ++line;
                            s.push_back(src[i]);
                        }
                        ++i;
                    }
                    if (i >= n) return std::unexpected("Line " + std::to_string(line) + ": Unterminated string literal.");
                    ++i; // closing quote
                    out.push_back({ TokKind::String, std::move(s), 0.0, line });
                    continue;
                }

                // Identifier / keyword
                if (std::isalpha(static_cast<unsigned char>(c)) || c == '_')
                {
                    const usize start = i;
                    while (i < n && (std::isalnum(static_cast<unsigned char>(src[i])) || src[i] == '_')) ++i;
                    const std::string id = src.substr(start, i - start);
                    TokKind k = TokKind::Ident;
                    if (id == "var" || id == "let") k = TokKind::KwVar;
                    else if (id == "fn" || id == "function") k = TokKind::KwFn;
                    else if (id == "if")     k = TokKind::KwIf;
                    else if (id == "else")   k = TokKind::KwElse;
                    else if (id == "while")  k = TokKind::KwWhile;
                    else if (id == "return") k = TokKind::KwReturn;
                    else if (id == "true")   k = TokKind::KwTrue;
                    else if (id == "false")  k = TokKind::KwFalse;
                    out.push_back({ k, id, 0.0, line });
                    continue;
                }

                // Two-char operators
                if (i + 1 < n)
                {
                    const char c2 = src[i + 1];
                    if (c == '=' && c2 == '=') { out.push_back({ TokKind::Eq,  "==", 0, line }); i += 2; continue; }
                    if (c == '!' && c2 == '=') { out.push_back({ TokKind::Neq, "!=", 0, line }); i += 2; continue; }
                    if (c == '<' && c2 == '=') { out.push_back({ TokKind::Le,  "<=", 0, line }); i += 2; continue; }
                    if (c == '>' && c2 == '=') { out.push_back({ TokKind::Ge,  ">=", 0, line }); i += 2; continue; }
                    if (c == '&' && c2 == '&') { out.push_back({ TokKind::And, "&&", 0, line }); i += 2; continue; }
                    if (c == '|' && c2 == '|') { out.push_back({ TokKind::Or,  "||", 0, line }); i += 2; continue; }
                }

                TokKind single = TokKind::Eof;
                switch (c)
                {
                    case '(': single = TokKind::LParen;  break;
                    case ')': single = TokKind::RParen;  break;
                    case '{': single = TokKind::LBrace;  break;
                    case '}': single = TokKind::RBrace;  break;
                    case ',': single = TokKind::Comma;   break;
                    case ';': single = TokKind::Semi;    break;
                    case '+': single = TokKind::Plus;    break;
                    case '-': single = TokKind::Minus;   break;
                    case '*': single = TokKind::Star;    break;
                    case '/': single = TokKind::Slash;   break;
                    case '%': single = TokKind::Percent; break;
                    case '!': single = TokKind::Bang;    break;
                    case '=': single = TokKind::Assign;  break;
                    case '<': single = TokKind::Lt;      break;
                    case '>': single = TokKind::Gt;      break;
                    default:
                        return std::unexpected("Line " + std::to_string(line) + ": Unexpected character '" + std::string(1, c) + "'.");
                }
                out.push_back({ single, std::string(1, c), 0.0, line });
                ++i;
            }
            out.push_back({ TokKind::Eof, "", 0.0, line });
            return out;
        }

        // AST Node Definitions
        struct Expr
        {
            enum class Kind : u8 { Literal, Var, Unary, Binary, Assign, Call };
            Kind kind{ Kind::Literal };
            ScriptValue literal{};
            std::string name;
            TokKind op{ TokKind::Plus };
            std::unique_ptr<Expr> lhs;
            std::unique_ptr<Expr> rhs;
            std::vector<std::unique_ptr<Expr>> args;
        };

        struct Stmt
        {
            enum class Kind : u8 { VarDecl, ExprStmt, Block, If, While, Return };
            Kind kind{ Kind::ExprStmt };
            std::string name;
            std::unique_ptr<Expr> expr;
            std::vector<std::unique_ptr<Stmt>> body;
            std::unique_ptr<Stmt> thenBranch;
            std::unique_ptr<Stmt> elseBranch;
        };

        struct FnDecl
        {
            std::string name;
            std::vector<std::string> params;
            std::vector<std::unique_ptr<Stmt>> body;
        };
    } // anonymous namespace

    struct AcheronScriptVM::Program
    {
        std::vector<std::unique_ptr<Stmt>> topLevelStmts;
        std::unordered_map<std::string, FnDecl> functions;
    };

    namespace
    {
        class Parser final
        {
        public:
            explicit Parser(std::vector<Token> toks) : m_toks(std::move(toks)) {}

            Result<std::shared_ptr<AcheronScriptVM::Program>> parseProgram()
            {
                auto prog = std::make_shared<AcheronScriptVM::Program>();
                while (!check(TokKind::Eof))
                {
                    if (check(TokKind::KwFn))
                    {
                        auto fn = parseFnDecl();
                        if (!fn) return std::unexpected(fn.error());
                        prog->functions[fn->name] = std::move(*fn);
                    }
                    else
                    {
                        auto st = parseStmt();
                        if (!st) return std::unexpected(st.error());
                        prog->topLevelStmts.push_back(std::move(*st));
                    }
                }
                return prog;
            }

        private:
            const Token& peek(usize off = 0) const noexcept
            {
                const usize idx = (std::min)(m_pos + off, m_toks.size() - 1);
                return m_toks[idx];
            }
            bool check(TokKind k) const noexcept { return peek().kind == k; }
            Token advance() noexcept
            {
                const Token t = peek();
                if (m_pos + 1 < m_toks.size()) ++m_pos;
                return t;
            }
            bool match(TokKind k) noexcept
            {
                if (!check(k)) return false;
                advance();
                return true;
            }
            Result<Token> expect(TokKind k, const char* msg)
            {
                if (check(k)) return advance();
                return std::unexpected("Line " + std::to_string(peek().line) + ": Expected " + msg + ", got '" + peek().text + "'.");
            }

            Result<FnDecl> parseFnDecl()
            {
                advance(); // fn
                auto nameTok = expect(TokKind::Ident, "function name");
                if (!nameTok) return std::unexpected(nameTok.error());
                if (auto e = expect(TokKind::LParen, "'('"); !e) return std::unexpected(e.error());

                FnDecl fn{};
                fn.name = nameTok->text;
                if (!check(TokKind::RParen))
                {
                    do
                    {
                        auto p = expect(TokKind::Ident, "parameter name");
                        if (!p) return std::unexpected(p.error());
                        fn.params.push_back(p->text);
                    } while (match(TokKind::Comma));
                }
                if (auto e = expect(TokKind::RParen, "')'"); !e) return std::unexpected(e.error());
                if (auto e = expect(TokKind::LBrace, "'{'"); !e) return std::unexpected(e.error());

                while (!check(TokKind::RBrace) && !check(TokKind::Eof))
                {
                    auto st = parseStmt();
                    if (!st) return std::unexpected(st.error());
                    fn.body.push_back(std::move(*st));
                }
                if (auto e = expect(TokKind::RBrace, "'}'"); !e) return std::unexpected(e.error());
                return fn;
            }

            Result<std::unique_ptr<Stmt>> parseStmt()
            {
                if (check(TokKind::KwVar))
                {
                    advance();
                    auto nm = expect(TokKind::Ident, "variable name");
                    if (!nm) return std::unexpected(nm.error());
                    auto st = std::make_unique<Stmt>();
                    st->kind = Stmt::Kind::VarDecl;
                    st->name = nm->text;
                    if (match(TokKind::Assign))
                    {
                        auto e = parseExpr();
                        if (!e) return std::unexpected(e.error());
                        st->expr = std::move(*e);
                    }
                    match(TokKind::Semi);
                    return st;
                }
                if (check(TokKind::LBrace))
                {
                    advance();
                    auto blk = std::make_unique<Stmt>();
                    blk->kind = Stmt::Kind::Block;
                    while (!check(TokKind::RBrace) && !check(TokKind::Eof))
                    {
                        auto s = parseStmt();
                        if (!s) return std::unexpected(s.error());
                        blk->body.push_back(std::move(*s));
                    }
                    if (auto e = expect(TokKind::RBrace, "'}'"); !e) return std::unexpected(e.error());
                    return blk;
                }
                if (check(TokKind::KwIf))
                {
                    advance();
                    if (auto e = expect(TokKind::LParen, "'('"); !e) return std::unexpected(e.error());
                    auto cond = parseExpr();
                    if (!cond) return std::unexpected(cond.error());
                    if (auto e = expect(TokKind::RParen, "')'"); !e) return std::unexpected(e.error());
                    auto thenSt = parseStmt();
                    if (!thenSt) return std::unexpected(thenSt.error());
                    auto st = std::make_unique<Stmt>();
                    st->kind = Stmt::Kind::If;
                    st->expr = std::move(*cond);
                    st->thenBranch = std::move(*thenSt);
                    if (match(TokKind::KwElse))
                    {
                        auto elseSt = parseStmt();
                        if (!elseSt) return std::unexpected(elseSt.error());
                        st->elseBranch = std::move(*elseSt);
                    }
                    return st;
                }
                if (check(TokKind::KwWhile))
                {
                    advance();
                    if (auto e = expect(TokKind::LParen, "'('"); !e) return std::unexpected(e.error());
                    auto cond = parseExpr();
                    if (!cond) return std::unexpected(cond.error());
                    if (auto e = expect(TokKind::RParen, "')'"); !e) return std::unexpected(e.error());
                    auto bodySt = parseStmt();
                    if (!bodySt) return std::unexpected(bodySt.error());
                    auto st = std::make_unique<Stmt>();
                    st->kind = Stmt::Kind::While;
                    st->expr = std::move(*cond);
                    st->thenBranch = std::move(*bodySt);
                    return st;
                }
                if (check(TokKind::KwReturn))
                {
                    advance();
                    auto st = std::make_unique<Stmt>();
                    st->kind = Stmt::Kind::Return;
                    if (!check(TokKind::Semi) && !check(TokKind::RBrace))
                    {
                        auto e = parseExpr();
                        if (!e) return std::unexpected(e.error());
                        st->expr = std::move(*e);
                    }
                    match(TokKind::Semi);
                    return st;
                }

                auto e = parseExpr();
                if (!e) return std::unexpected(e.error());
                match(TokKind::Semi);
                auto st = std::make_unique<Stmt>();
                st->kind = Stmt::Kind::ExprStmt;
                st->expr = std::move(*e);
                return st;
            }

            Result<std::unique_ptr<Expr>> parseExpr() { return parseAssign(); }

            Result<std::unique_ptr<Expr>> parseAssign()
            {
                if (check(TokKind::Ident) && peek(1).kind == TokKind::Assign)
                {
                    const std::string name = advance().text;
                    advance(); // '='
                    auto val = parseAssign();
                    if (!val) return std::unexpected(val.error());
                    auto e = std::make_unique<Expr>();
                    e->kind = Expr::Kind::Assign;
                    e->name = name;
                    e->rhs  = std::move(*val);
                    return e;
                }
                return parseOr();
            }

            Result<std::unique_ptr<Expr>> parseOr()
            {
                auto left = parseAnd();
                if (!left) return left;
                while (match(TokKind::Or))
                {
                    auto right = parseAnd();
                    if (!right) return right;
                    auto b = std::make_unique<Expr>();
                    b->kind = Expr::Kind::Binary; b->op = TokKind::Or;
                    b->lhs = std::move(*left); b->rhs = std::move(*right);
                    left = std::move(b);
                }
                return left;
            }

            Result<std::unique_ptr<Expr>> parseAnd()
            {
                auto left = parseEquality();
                if (!left) return left;
                while (match(TokKind::And))
                {
                    auto right = parseEquality();
                    if (!right) return right;
                    auto b = std::make_unique<Expr>();
                    b->kind = Expr::Kind::Binary; b->op = TokKind::And;
                    b->lhs = std::move(*left); b->rhs = std::move(*right);
                    left = std::move(b);
                }
                return left;
            }

            Result<std::unique_ptr<Expr>> parseEquality()
            {
                auto left = parseComparison();
                if (!left) return left;
                while (check(TokKind::Eq) || check(TokKind::Neq))
                {
                    const TokKind op = advance().kind;
                    auto right = parseComparison();
                    if (!right) return right;
                    auto b = std::make_unique<Expr>();
                    b->kind = Expr::Kind::Binary; b->op = op;
                    b->lhs = std::move(*left); b->rhs = std::move(*right);
                    left = std::move(b);
                }
                return left;
            }

            Result<std::unique_ptr<Expr>> parseComparison()
            {
                auto left = parseAdditive();
                if (!left) return left;
                while (check(TokKind::Lt) || check(TokKind::Le) || check(TokKind::Gt) || check(TokKind::Ge))
                {
                    const TokKind op = advance().kind;
                    auto right = parseAdditive();
                    if (!right) return right;
                    auto b = std::make_unique<Expr>();
                    b->kind = Expr::Kind::Binary; b->op = op;
                    b->lhs = std::move(*left); b->rhs = std::move(*right);
                    left = std::move(b);
                }
                return left;
            }

            Result<std::unique_ptr<Expr>> parseAdditive()
            {
                auto left = parseMultiplicative();
                if (!left) return left;
                while (check(TokKind::Plus) || check(TokKind::Minus))
                {
                    const TokKind op = advance().kind;
                    auto right = parseMultiplicative();
                    if (!right) return right;
                    auto b = std::make_unique<Expr>();
                    b->kind = Expr::Kind::Binary; b->op = op;
                    b->lhs = std::move(*left); b->rhs = std::move(*right);
                    left = std::move(b);
                }
                return left;
            }

            Result<std::unique_ptr<Expr>> parseMultiplicative()
            {
                auto left = parseUnary();
                if (!left) return left;
                while (check(TokKind::Star) || check(TokKind::Slash) || check(TokKind::Percent))
                {
                    const TokKind op = advance().kind;
                    auto right = parseUnary();
                    if (!right) return right;
                    auto b = std::make_unique<Expr>();
                    b->kind = Expr::Kind::Binary; b->op = op;
                    b->lhs = std::move(*left); b->rhs = std::move(*right);
                    left = std::move(b);
                }
                return left;
            }

            Result<std::unique_ptr<Expr>> parseUnary()
            {
                if (check(TokKind::Minus) || check(TokKind::Bang))
                {
                    const TokKind op = advance().kind;
                    auto sub = parseUnary();
                    if (!sub) return sub;
                    auto u = std::make_unique<Expr>();
                    u->kind = Expr::Kind::Unary; u->op = op; u->rhs = std::move(*sub);
                    return u;
                }
                return parsePrimary();
            }

            Result<std::unique_ptr<Expr>> parsePrimary()
            {
                if (check(TokKind::Number))
                {
                    const Token t = advance();
                    auto e = std::make_unique<Expr>();
                    e->kind = Expr::Kind::Literal;
                    e->literal = ScriptValue::makeNumber(t.numVal);
                    return e;
                }
                if (check(TokKind::String))
                {
                    const Token t = advance();
                    auto e = std::make_unique<Expr>();
                    e->kind = Expr::Kind::Literal;
                    e->literal = ScriptValue::makeString(t.text);
                    return e;
                }
                if (match(TokKind::KwTrue))
                {
                    auto e = std::make_unique<Expr>();
                    e->kind = Expr::Kind::Literal; e->literal = ScriptValue::makeBool(true);
                    return e;
                }
                if (match(TokKind::KwFalse))
                {
                    auto e = std::make_unique<Expr>();
                    e->kind = Expr::Kind::Literal; e->literal = ScriptValue::makeBool(false);
                    return e;
                }
                if (match(TokKind::LParen))
                {
                    auto inner = parseExpr();
                    if (!inner) return inner;
                    if (auto e = expect(TokKind::RParen, "')'"); !e) return std::unexpected(e.error());
                    return inner;
                }
                if (check(TokKind::Ident))
                {
                    const Token id = advance();
                    if (match(TokKind::LParen))
                    {
                        auto call = std::make_unique<Expr>();
                        call->kind = Expr::Kind::Call;
                        call->name = id.text;
                        if (!check(TokKind::RParen))
                        {
                            do
                            {
                                auto a = parseExpr();
                                if (!a) return std::unexpected(a.error());
                                call->args.push_back(std::move(*a));
                            } while (match(TokKind::Comma));
                        }
                        if (auto e = expect(TokKind::RParen, "')'"); !e) return std::unexpected(e.error());
                        return call;
                    }
                    auto v = std::make_unique<Expr>();
                    v->kind = Expr::Kind::Var;
                    v->name = id.text;
                    return v;
                }
                return std::unexpected("Line " + std::to_string(peek().line) + ": Unexpected token '" + peek().text + "'.");
            }

            std::vector<Token> m_toks;
            usize m_pos{ 0 };
        };

        int resolveKeyName(const ScriptValue& v)
        {
            if (v.kind == ScriptValue::Kind::Number) return static_cast<int>(v.number);
            if (v.kind != ScriptValue::Kind::String || v.text.empty()) return 0;
            std::string k = v.text;
            for (char& c : k) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            if (k.size() == 1) return static_cast<int>(k[0]);
            if (k == "SPACE") return 0x20;
            if (k == "SHIFT") return 0x10;
            if (k == "CTRL")  return 0x11;
            if (k == "ENTER") return 0x0D;
            if (k == "ESC")   return 0x1B;
            return 0;
        }

        // Runtime Evaluator
        class Evaluator final
        {
        public:
            static constexpr u32 kMaxInstructions = 12000;

            Evaluator(
                const AcheronScriptVM::Program& prog,
                std::unordered_map<std::string, ScriptValue>& globals,
                ScriptHostContext& host)
                : m_prog(prog), m_globals(globals), m_host(host)
            {}

            Result<ScriptValue> execBlock(const std::vector<std::unique_ptr<Stmt>>& stmts,
                                          std::unordered_map<std::string, ScriptValue>* locals,
                                          bool& didReturn)
            {
                for (const auto& s : stmts)
                {
                    auto r = execStmt(*s, locals, didReturn);
                    if (!r) return r;
                    if (didReturn) return r;
                }
                return ScriptValue::makeNull();
            }

            Result<ScriptValue> invokeFunction(const std::string& name, const std::vector<ScriptValue>& args)
            {
                if (++m_depth > 24) return std::unexpected("Script recursion limit exceeded.");
                struct Guard { u32& d; ~Guard() { --d; } } guard{ m_depth };

                // Check user-defined functions first
                if (auto it = m_prog.functions.find(name); it != m_prog.functions.end())
                {
                    const auto& fn = it->second;
                    std::unordered_map<std::string, ScriptValue> locals;
                    for (usize i = 0; i < fn.params.size(); ++i)
                    {
                        locals[fn.params[i]] = (i < args.size()) ? args[i] : ScriptValue::makeNull();
                    }
                    bool didReturn = false;
                    return execBlock(fn.body, &locals, didReturn);
                }

                // Built-in Engine & Math API
                return callBuiltin(name, args);
            }

        private:
            bool tickBudget(std::string& errOut)
            {
                if (++m_steps > kMaxInstructions)
                {
                    errOut = "Instruction budget exceeded (possible infinite loop).";
                    return false;
                }
                return true;
            }

            Result<ScriptValue> execStmt(const Stmt& s, std::unordered_map<std::string, ScriptValue>* locals, bool& didReturn)
            {
                std::string budgetErr;
                if (!tickBudget(budgetErr)) return std::unexpected(budgetErr);

                switch (s.kind)
                {
                    case Stmt::Kind::VarDecl:
                    {
                        ScriptValue val = ScriptValue::makeNull();
                        if (s.expr)
                        {
                            auto r = evalExpr(*s.expr, locals);
                            if (!r) return r;
                            val = std::move(*r);
                        }
                        if (locals) (*locals)[s.name] = std::move(val);
                        else        m_globals[s.name] = std::move(val);
                        return ScriptValue::makeNull();
                    }
                    case Stmt::Kind::ExprStmt:
                        return evalExpr(*s.expr, locals);
                    case Stmt::Kind::Block:
                        return execBlock(s.body, locals, didReturn);
                    case Stmt::Kind::If:
                    {
                        auto c = evalExpr(*s.expr, locals);
                        if (!c) return c;
                        if (c->asBool()) return execStmt(*s.thenBranch, locals, didReturn);
                        if (s.elseBranch) return execStmt(*s.elseBranch, locals, didReturn);
                        return ScriptValue::makeNull();
                    }
                    case Stmt::Kind::While:
                    {
                        while (true)
                        {
                            if (!tickBudget(budgetErr)) return std::unexpected(budgetErr);
                            auto c = evalExpr(*s.expr, locals);
                            if (!c) return c;
                            if (!c->asBool()) break;
                            auto b = execStmt(*s.thenBranch, locals, didReturn);
                            if (!b) return b;
                            if (didReturn) return b;
                        }
                        return ScriptValue::makeNull();
                    }
                    case Stmt::Kind::Return:
                    {
                        ScriptValue val = ScriptValue::makeNull();
                        if (s.expr)
                        {
                            auto r = evalExpr(*s.expr, locals);
                            if (!r) return r;
                            val = std::move(*r);
                        }
                        didReturn = true;
                        return val;
                    }
                }
                return ScriptValue::makeNull();
            }

            Result<ScriptValue> evalExpr(const Expr& e, std::unordered_map<std::string, ScriptValue>* locals)
            {
                switch (e.kind)
                {
                    case Expr::Kind::Literal:
                        return e.literal;
                    case Expr::Kind::Var:
                    {
                        if (locals)
                        {
                            if (auto it = locals->find(e.name); it != locals->end()) return it->second;
                        }
                        if (auto it = m_globals.find(e.name); it != m_globals.end()) return it->second;
                        return ScriptValue::makeNumber(0.0);
                    }
                    case Expr::Kind::Assign:
                    {
                        auto rv = evalExpr(*e.rhs, locals);
                        if (!rv) return rv;
                        if (locals && locals->contains(e.name)) (*locals)[e.name] = *rv;
                        else if (m_globals.contains(e.name))    m_globals[e.name] = *rv;
                        else if (locals)                        (*locals)[e.name] = *rv;
                        else                                    m_globals[e.name] = *rv;
                        return *rv;
                    }
                    case Expr::Kind::Unary:
                    {
                        auto rv = evalExpr(*e.rhs, locals);
                        if (!rv) return rv;
                        if (e.op == TokKind::Minus) return ScriptValue::makeNumber(-rv->asNumber());
                        if (e.op == TokKind::Bang)  return ScriptValue::makeBool(!rv->asBool());
                        return *rv;
                    }
                    case Expr::Kind::Binary:
                    {
                        auto lv = evalExpr(*e.lhs, locals);
                        if (!lv) return lv;
                        if (e.op == TokKind::And)
                        {
                            if (!lv->asBool()) return ScriptValue::makeBool(false);
                            auto rv = evalExpr(*e.rhs, locals);
                            return rv ? Result<ScriptValue>(ScriptValue::makeBool(rv->asBool())) : rv;
                        }
                        if (e.op == TokKind::Or)
                        {
                            if (lv->asBool()) return ScriptValue::makeBool(true);
                            auto rv = evalExpr(*e.rhs, locals);
                            return rv ? Result<ScriptValue>(ScriptValue::makeBool(rv->asBool())) : rv;
                        }
                        auto rv = evalExpr(*e.rhs, locals);
                        if (!rv) return rv;

                        if (e.op == TokKind::Plus && (lv->kind == ScriptValue::Kind::String || rv->kind == ScriptValue::Kind::String))
                            return ScriptValue::makeString(lv->toString() + rv->toString());

                        const f64 a = lv->asNumber(), b = rv->asNumber();
                        switch (e.op)
                        {
                            case TokKind::Plus:    return ScriptValue::makeNumber(a + b);
                            case TokKind::Minus:   return ScriptValue::makeNumber(a - b);
                            case TokKind::Star:    return ScriptValue::makeNumber(a * b);
                            case TokKind::Slash:   return ScriptValue::makeNumber(std::abs(b) > 1e-12 ? (a / b) : 0.0);
                            case TokKind::Percent: return ScriptValue::makeNumber(std::abs(b) > 1e-12 ? std::fmod(a, b) : 0.0);
                            case TokKind::Eq:
                                if (lv->kind == ScriptValue::Kind::String && rv->kind == ScriptValue::Kind::String)
                                    return ScriptValue::makeBool(lv->text == rv->text);
                                return ScriptValue::makeBool(std::abs(a - b) < 1e-6);
                            case TokKind::Neq:
                                if (lv->kind == ScriptValue::Kind::String && rv->kind == ScriptValue::Kind::String)
                                    return ScriptValue::makeBool(lv->text != rv->text);
                                return ScriptValue::makeBool(std::abs(a - b) >= 1e-6);
                            case TokKind::Lt: return ScriptValue::makeBool(a < b);
                            case TokKind::Le: return ScriptValue::makeBool(a <= b);
                            case TokKind::Gt: return ScriptValue::makeBool(a > b);
                            case TokKind::Ge: return ScriptValue::makeBool(a >= b);
                            default: break;
                        }
                        return ScriptValue::makeNull();
                    }
                    case Expr::Kind::Call:
                    {
                        std::vector<ScriptValue> vals;
                        vals.reserve(e.args.size());
                        for (const auto& a : e.args)
                        {
                            auto r = evalExpr(*a, locals);
                            if (!r) return r;
                            vals.push_back(std::move(*r));
                        }
                        return invokeFunction(e.name, vals);
                    }
                }
                return ScriptValue::makeNull();
            }

            Result<ScriptValue> callBuiltin(const std::string& fn, const std::vector<ScriptValue>& a)
            {
                auto argF = [&](usize idx, f32 def = 0.0f) -> f32 { return (idx < a.size()) ? a[idx].asFloat() : def; };

                // Math & Time
                if (fn == "sin")   return ScriptValue::makeNumber(std::sin(argF(0)));
                if (fn == "cos")   return ScriptValue::makeNumber(std::cos(argF(0)));
                if (fn == "tan")   return ScriptValue::makeNumber(std::tan(argF(0)));
                if (fn == "sqrt")  return ScriptValue::makeNumber(std::sqrt((std::max)(0.0f, argF(0))));
                if (fn == "abs")   return ScriptValue::makeNumber(std::abs(argF(0)));
                if (fn == "floor") return ScriptValue::makeNumber(std::floor(argF(0)));
                if (fn == "ceil")  return ScriptValue::makeNumber(std::ceil(argF(0)));
                if (fn == "min")   return ScriptValue::makeNumber((std::min)(argF(0), argF(1)));
                if (fn == "max")   return ScriptValue::makeNumber((std::max)(argF(0), argF(1)));
                if (fn == "clamp") return ScriptValue::makeNumber(std::clamp(argF(0), argF(1), argF(2)));
                if (fn == "lerp")  return ScriptValue::makeNumber(argF(0) + (argF(1) - argF(0)) * argF(2));
                if (fn == "pow")   return ScriptValue::makeNumber(std::pow(argF(0), argF(1)));
                if (fn == "time")  return ScriptValue::makeNumber(m_host.elapsedTime);
                if (fn == "dt")    return ScriptValue::makeNumber(m_host.deltaTime);

                // Logging
                if (fn == "log")
                {
                    std::string msg;
                    for (usize i = 0; i < a.size(); ++i) { if (i) msg += " "; msg += a[i].toString(); }
                    ACH_LOG_INFO("Script", "{}", msg);
                    return ScriptValue::makeNull();
                }

                // Input
                if (fn == "isKeyDown" && m_host.input && !a.empty())
                    return ScriptValue::makeBool(m_host.input->isKeyDown(resolveKeyName(a[0])));
                if (fn == "isKeyPressed" && m_host.input && !a.empty())
                    return ScriptValue::makeBool(m_host.input->isKeyPressed(resolveKeyName(a[0])));

                // Gameplay HUD & Score
                if (fn == "showBanner" && m_host.onBanner && !a.empty())
                {
                    m_host.onBanner(a[0].toString());
                    return ScriptValue::makeNull();
                }
                if (fn == "addScore" && m_host.onAddScore)
                {
                    m_host.onAddScore(static_cast<i32>(argF(0)));
                    return ScriptValue::makeNull();
                }
                if (fn == "playSound" && m_host.audio)
                {
                    const std::string s = !a.empty() ? a[0].toString() : "click";
                    const f32 vol = argF(1, 0.7f);
                    SoundEffect fx = SoundEffect::UiClick;
                    if (s == "powerup" || s == "jump") fx = SoundEffect::JumpImpulse;
                    else if (s == "shoot")             fx = SoundEffect::ProjectileFire;
                    else if (s == "impact")            fx = SoundEffect::CollisionHeavy;
                    m_host.audio->playEffect(fx, vol);
                    return ScriptValue::makeNull();
                }

                // Scene & Entity API
                if (!m_host.scene || !m_host.self.isValid() || !m_host.scene->registry().isAlive(m_host.self))
                    return ScriptValue::makeNumber(0.0);

                auto& reg = m_host.scene->registry();
                auto* tr  = reg.tryGet<ecs::TransformComponent>(m_host.self);

                if (fn == "getPosX") return ScriptValue::makeNumber(tr ? tr->position.x : 0.0f);
                if (fn == "getPosY") return ScriptValue::makeNumber(tr ? tr->position.y : 0.0f);
                if (fn == "getPosZ") return ScriptValue::makeNumber(tr ? tr->position.z : 0.0f);
                if (fn == "setPos" && tr)
                {
                    tr->position = { argF(0), argF(1), argF(2) };
                    return ScriptValue::makeNull();
                }
                if (fn == "move" && tr)
                {
                    tr->position += Vec3{ argF(0), argF(1), argF(2) };
                    return ScriptValue::makeNull();
                }
                if (fn == "rotate" && tr)
                {
                    tr->rotation = (tr->rotation * Quat::fromEulerDegrees({ argF(0), argF(1), argF(2) })).normalized();
                    return ScriptValue::makeNull();
                }
                if (fn == "setScale" && tr)
                {
                    tr->scale = { (std::max)(0.01f, argF(0, 1.0f)), (std::max)(0.01f, argF(1, 1.0f)), (std::max)(0.01f, argF(2, 1.0f)) };
                    return ScriptValue::makeNull();
                }
                if (fn == "distToPlayer" && tr)
                {
                    ecs::EntityId p = m_host.scene->findPrimaryAvatar();
                    if (!p.isValid()) p = m_host.scene->findEntityByName("Player_Sentinel");
                    if (p.isValid())
                    {
                        if (const auto* ptr = reg.tryGet<ecs::TransformComponent>(p))
                            return ScriptValue::makeNumber((ptr->worldPosition - tr->worldPosition).length());
                    }
                    return ScriptValue::makeNumber(999.0);
                }
                if (fn == "distTo" && tr && !a.empty())
                {
                    const ecs::EntityId target = m_host.scene->findEntityByName(a[0].toString());
                    if (target.isValid())
                    {
                        if (const auto* ttr = reg.tryGet<ecs::TransformComponent>(target))
                            return ScriptValue::makeNumber((ttr->worldPosition - tr->worldPosition).length());
                    }
                    return ScriptValue::makeNumber(999.0);
                }
                if (fn == "setLightIntensity")
                {
                    if (auto* l = reg.tryGet<ecs::LightComponent>(m_host.self)) l->intensity = (std::max)(0.0f, argF(0));
                    return ScriptValue::makeNull();
                }
                if (fn == "setLightColor")
                {
                    if (auto* l = reg.tryGet<ecs::LightComponent>(m_host.self)) l->color = { argF(0, 1), argF(1, 1), argF(2, 1) };
                    return ScriptValue::makeNull();
                }
                if (fn == "setLightRange")
                {
                    if (auto* l = reg.tryGet<ecs::LightComponent>(m_host.self)) l->range = (std::max)(0.5f, argF(0, 10.0f));
                    return ScriptValue::makeNull();
                }
                if (fn == "setColorTint")
                {
                    if (auto* mr = reg.tryGet<ecs::MeshRendererComponent>(m_host.self))
                        mr->colorTint = { argF(0, 1), argF(1, 1), argF(2, 1), argF(3, 1) };
                    return ScriptValue::makeNull();
                }
                if (fn == "burstParticles")
                {
                    const u32 count = static_cast<u32>((std::max)(1.0f, argF(0, 20.0f)));
                    auto* em = reg.tryGet<ecs::EmberEmitterComponent>(m_host.self);
                    if (!em)
                    {
                        em = &reg.emplace<ecs::EmberEmitterComponent>(m_host.self);
                        em->settings = EmberEmitterSettings::fromPreset(EmberPreset::ArcaneSparks);
                        em->settings.emitRate = 0.0f;
                    }
                    em->burst(count);
                    return ScriptValue::makeNull();
                }
                if (fn == "applyImpulse")
                {
                    if (auto* rb = reg.tryGet<ecs::RigidBodyComponent>(m_host.self))
                        rb->applyImpulse({ argF(0), argF(1), argF(2) });
                    return ScriptValue::makeNull();
                }
                if (fn == "spawnOrb" && m_host.assets)
                {
                    const Vec3 pos = (a.size() >= 3) ? Vec3{ argF(0), argF(1), argF(2) } : (tr ? tr->worldPosition + Vec3{ 0, 2.0f, 0 } : Vec3{ 0, 2.0f, 0 });
                    (void)m_host.scene->spawnPrimitive(*m_host.assets, "ScriptedOrb", "Sphere", "AetherCyanGlow",
                        pos, { 0.45f, 0.45f, 0.45f }, ecs::BodyType::Dynamic, 1.5f, ecs::ColliderShape::Sphere);
                    return ScriptValue::makeNull();
                }

                return std::unexpected("Unknown script function '" + fn + "'.");
            }

            const AcheronScriptVM::Program& m_prog;
            std::unordered_map<std::string, ScriptValue>& m_globals;
            ScriptHostContext& m_host;
            u32 m_steps{ 0 };
            u32 m_depth{ 0 };
        };
    } // anonymous namespace

    AcheronScriptVM::AcheronScriptVM() = default;
    AcheronScriptVM::~AcheronScriptVM() = default;

    Result<void> AcheronScriptVM::compile(const std::string& source, const std::string& debugName)
    {
        m_sourceName = debugName;
        m_lastError.clear();

        auto toks = tokenize(source);
        if (!toks)
        {
            m_lastError = toks.error();
            return std::unexpected(m_lastError);
        }

        Parser parser(std::move(*toks));
        auto prog = parser.parseProgram();
        if (!prog)
        {
            m_lastError = prog.error();
            return std::unexpected(m_lastError);
        }

        m_program = std::move(*prog);
        resetState();
        return {};
    }

    void AcheronScriptVM::resetState()
    {
        m_globals.clear();
        if (!m_program) return;

        ScriptHostContext emptyHost{};
        Evaluator eval(*m_program, m_globals, emptyHost);
        bool didReturn = false;
        auto res = eval.execBlock(m_program->topLevelStmts, nullptr, didReturn);
        if (!res) m_lastError = res.error();
    }

    bool AcheronScriptVM::hasFunction(const std::string& fnName) const
    {
        return m_program && m_program->functions.contains(fnName);
    }

    Result<ScriptValue> AcheronScriptVM::callFunction(
        const std::string& fnName,
        const std::vector<ScriptValue>& args,
        ScriptHostContext& host)
    {
        if (!m_program) return std::unexpected("Script not compiled.");
        if (!m_program->functions.contains(fnName)) return ScriptValue::makeNull();

        Evaluator eval(*m_program, m_globals, host);
        auto res = eval.invokeFunction(fnName, args);
        if (!res) m_lastError = res.error();
        return res;
    }
}
