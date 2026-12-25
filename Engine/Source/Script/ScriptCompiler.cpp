#include "ScriptNatives.h"
#include "ScriptProgram.h"
#include <Acheron/Entity/EntityClass.h>
#include <algorithm>
#include <format>
#include <optional>

namespace acheron::script
{
    using reflect::FieldInfo;
    using reflect::FieldType;
    using reflect::TypeInfo;

    FieldRef makeFieldRef(const TypeInfo* type, const FieldInfo& field)
    {
        FieldRef r{ type, field, {} };
        for (const std::string& n : field.enumNames) r.enumValues.emplace_back(n);
        return r;
    }

    namespace
    {
        struct Failure { std::string text; };

        bool assigns(const Expr& e)
        {
            if (e.kind == Expr::Kind::Assign) return true;
            for (const Expr* x : { e.cond.get(), e.lhs.get(), e.rhs.get() }) if (x && assigns(*x)) return true;
            return std::any_of(e.args.begin(), e.args.end(), [](const ExprPtr& a) { return assigns(*a); });
        }

        class Compiler
        {
        public:
            Compiler(Program& program, const entity::EntityClass* cls, bool watched) : m_p(program), m_cls(cls), m_watched(watched)
            {
                if (cls) for (const entity::ClassNode& c : cls->root.children) collectParts(c, "");
                if (cls) for (const std::string& path : cls->draftParts)
                    if (std::none_of(m_parts.begin(), m_parts.end(), [&](const auto& p) { return p.second == path; }))
                        m_parts.emplace_back(path.substr(path.rfind('/') + 1), path);  // rfind: npos + 1 == 0
            }

            void run(std::vector<Script>& scripts, const std::vector<ScriptSource>& sources)
            {
                // Every name is known before the first line is compiled.
                std::vector<std::vector<u32>> codeOf(scripts.size());
                for (usize l = 0; l < scripts.size(); ++l)
                {
                    m_where = sources[l].path;
                    m_graph = scripts[l].graph;
                    m_p.layers.push_back({ sources[l].path, {}, -1, m_graph });
                    for (const Variable& v : scripts[l].variables)
                    {
                        if (m_p.variableIndex.contains(v.name)) fail(v.line, std::format("the variable '{}' exists already{}", v.name, l ? ", here or in a parent class" : ""));
                        if (property(v.name)) fail(v.line, std::format("'{}' is a property of the class already", v.name));
                        m_p.variableIndex[v.name] = static_cast<u32>(m_p.variables.size());
                        m_p.variables.push_back(v.name);
                    }
                    m_functions.emplace_back();
                    for (const Function& f : scripts[l].functions)
                    {
                        const u32 code = static_cast<u32>(m_p.codes.size());
                        codeOf[l].push_back(code);
                        m_p.codes.push_back({ f.name, {}, {}, 0, static_cast<u16>(f.params.size()), static_cast<u16>(l) });
                        if (f.isEvent) { m_p.layers[l].handlers[f.name] = { code, f.isOverride }; continue; }
                        m_functions[l][f.name]  = code;
                        m_p.functions[f.name]   = code;
                    }
                }
                for (usize l = 0; l < scripts.size(); ++l)
                {
                    m_where   = sources[l].path;
                    m_layer   = static_cast<u16>(l);
                    m_lenient = scripts[l].lenient && !m_cls;
                    m_graph   = scripts[l].graph;
                    m_firstWatch = static_cast<u32>(m_p.watches.size());
                    if (m_watched) for (const Script::Watch& w : scripts[l].watches) m_p.watches.push_back({ static_cast<u32>(l), w.node, w.pin });
                    if (!scripts[l].setup.empty())
                    {
                        m_p.layers[l].setup = static_cast<i32>(m_p.codes.size());
                        m_p.codes.push_back({ "(starting values)", {}, {}, 0, 0, m_layer });
                        m_f = {};
                        m_f.code = static_cast<u32>(m_p.layers[l].setup);
                        m_f.setup = true;
                        if (m_lenient) for (const StmtPtr& s : scripts[l].setup) madeByAssigning(*s, true);
                        for (const StmtPtr& s : scripts[l].setup) statement(*s);
                        finish(1);
                    }
                    for (usize i = 0; i < scripts[l].functions.size(); ++i)
                    {
                        const Function& f = scripts[l].functions[i];
                        m_f = {};
                        m_f.code = codeOf[l][i];
                        for (const std::string& p : f.params) (void)declare(p);
                        if (f.isEvent) m_f.event = f.name;
                        if (m_lenient) madeByAssigning(*f.body, false);
                        statement(*f.body);
                        finish(f.line);
                    }
                }
            }

        private:
            struct Local { std::string name; u16 reg{ 0 }; };
            struct Loop { std::vector<usize> breaks, continues; };
            struct Frame
            {
                u32 code{ 0 };
                std::vector<Local> locals;
                std::vector<Loop> loops;
                u16 next{ 0 }, most{ 0 };
                u32 line{ 1 };
                std::string event;
                bool setup{ false };
                u32 depth{ 0 };  // blocks around; variables of the script stand outside of all
            };
            // Where something can be stored; its parts are evaluated once.
            struct Place
            {
                enum class Kind : u8 { Local, Var, Prop, Field, Member, Index } kind{ Kind::Local };
                u8 axis{ 0 };                // of a field: 1..3
                u16 object{ 0 }, item{ 0 };  // register, variable, field ref ... ; field ref, name or index
                std::unique_ptr<Place> of;   // of a member: a vec3 is written back there
            };

            [[noreturn]] void fail(u32 line, const std::string& what) const { throw Failure{ std::format("{}{} {}: {}", m_where.empty() ? "" : m_where + ": ", m_graph ? "Node" : "Line", line, what) }; }

            // ---- names ----
            void collectParts(const entity::ClassNode& node, const std::string& above)
            {
                const std::string path = above.empty() ? node.id : above + "/" + node.id;
                m_parts.emplace_back(node.id, path);
                if (node.cls) return;  // its parts are its own business
                for (const entity::ClassNode& c : node.children) collectParts(c, path);
            }
            const FieldInfo* property(std::string_view name) const { return m_cls && m_cls->properties ? m_cls->properties->field(name) : nullptr; }
            const Local* local(std::string_view name) const
            {
                for (auto it = m_f.locals.rbegin(); it != m_f.locals.rend(); ++it) if (it->name == name) return &*it;
                return nullptr;
            }
            static const TypeInfo* component(std::string_view name)
            {
                const TypeInfo* t = reflect::TypeRegistry::instance().find(name);
                return t && t->isComponent ? t : nullptr;
            }
            i32 part(const std::string& name, u32 line)
            {
                const std::string* path = nullptr;
                for (const auto& [id, p] : m_parts)
                {
                    if (id != name) continue;
                    if (path) fail(line, std::format("two parts are called '{}': use part(\"{}\") or part(\"{}\")", name, *path, p));
                    path = &p;
                }
                return path ? static_cast<i32>(index(m_p.parts, *path)) : -1;
            }
            template <typename T>
            static u16 index(std::vector<T>& list, const T& value)
            {
                const auto it = std::find(list.begin(), list.end(), value);
                if (it != list.end()) return static_cast<u16>(it - list.begin());
                list.push_back(value);
                return static_cast<u16>(list.size() - 1);
            }
            u16 name(const std::string& n) { return index(m_p.names, n); }
            u16 constant(const Value& v)
            {
                for (usize i = 0; i < m_p.constants.size(); ++i)
                    if (m_p.constants[i].kind() == v.kind() && (v.kind() == ValueKind::Number ? m_p.constants[i].number() == v.number() : m_p.constants[i] == v)) return static_cast<u16>(i | kConstant);
                m_p.constants.push_back(v);
                return static_cast<u16>((m_p.constants.size() - 1) | kConstant);
            }
            u16 fieldRef(const TypeInfo* type, const FieldInfo& f)
            {
                for (usize i = 0; i < m_p.fields.size(); ++i) if (m_p.fields[i].type == type && m_p.fields[i].field.name == f.name) return static_cast<u16>(i);
                m_p.fields.push_back(makeFieldRef(type, f));
                return static_cast<u16>(m_p.fields.size() - 1);
            }

            // ---- code ----
            Code& code() { return m_p.codes[m_f.code]; }
            usize emit(Op op, u16 a = 0, u16 b = 0, u16 c = 0, u8 flag = 0)
            {
                code().code.push_back({ op, flag, a, b, c });
                code().lines.push_back(m_f.line);
                if (code().code.size() > 60000) fail(m_f.line, "this function is too long");
                return code().code.size() - 1;
            }
            u16 here() { return static_cast<u16>(code().code.size()); }
            void land(usize jump) { code().code[jump].b = here(); }
            u16 temp()
            {
                if (m_f.next >= 4000) fail(m_f.line, "too many variables in one function");
                const u16 r = m_f.next++;
                m_f.most = (std::max)(m_f.most, m_f.next);
                return r;
            }
            u16 declare(const std::string& n)
            {
                const u16 r = temp();
                m_f.locals.push_back({ n, r });
                return r;
            }
            void finish(u32 line)
            {
                m_f.line = line;
                emit(Op::Return, constant({}));
                code().registers = static_cast<u16>(m_f.most + 1);
            }

            // Scripts from before T21.3 make a variable by assigning to a new name.
            void madeByAssigning(const Expr& e, bool ofScript)
            {
                if (e.kind == Expr::Kind::Assign && e.lhs->kind == Expr::Kind::Name && !local(e.lhs->name) && !m_p.variableIndex.contains(e.lhs->name))
                {
                    if (ofScript)
                    {
                        m_p.variableIndex[e.lhs->name] = static_cast<u32>(m_p.variables.size());
                        m_p.variables.push_back(e.lhs->name);
                    }
                    else (void)declare(e.lhs->name);
                }
                for (const Expr* x : { e.cond.get(), e.lhs.get(), e.rhs.get() }) if (x) madeByAssigning(*x, ofScript);
                for (const ExprPtr& a : e.args) madeByAssigning(*a, ofScript);
            }
            void madeByAssigning(const Stmt& s, bool ofScript)
            {
                for (const Expr* x : { s.expr.get(), s.target.get(), s.step.get() }) if (x) madeByAssigning(*x, ofScript);
                for (const ExprPtr& a : s.args) madeByAssigning(*a, ofScript);
                for (const Stmt* x : { s.init.get(), s.body.get(), s.otherwise.get() }) if (x) madeByAssigning(*x, ofScript);
                for (const StmtPtr& x : s.block) madeByAssigning(*x, ofScript);
            }

            // ---- expressions ----
            // Component.field of the own entity, or entity.Component.field
            struct FieldAccess { u16 entity{ kSelf }, field{ 0 }; };
            std::optional<FieldAccess> fieldAccess(const Expr& e)
            {
                if (e.kind != Expr::Kind::Member) return std::nullopt;
                const Expr& owner = *e.lhs;
                const Expr* object = nullptr;
                if (owner.kind == Expr::Kind::Name) { if (local(owner.name) || m_p.variableIndex.contains(owner.name) || property(owner.name)) return std::nullopt; }
                else if (owner.kind == Expr::Kind::Member) object = owner.lhs.get();
                else return std::nullopt;
                const TypeInfo* type = component(owner.name);
                if (!type) return std::nullopt;
                const FieldInfo* f = type->field(e.name);
                if (!f)
                {
                    if (!object && part(owner.name, e.line) >= 0) return std::nullopt;
                    fail(e.line, std::format("{} has no field '{}'", owner.name, e.name));
                }
                FieldAccess out{ kSelf, fieldRef(type, *f) };
                if (object && !(object->kind == Expr::Kind::Name && object->name == "self" && !local("self"))) out.entity = operand(*object);
                return out;
            }

            // The value in some register or constant; nothing may be written to it.
            u16 operand(const Expr& e)
            {
                if (e.kind == Expr::Kind::Literal) return watch(e, constant(e.literal));
                if (e.kind == Expr::Kind::Name) if (const Local* l = local(e.name)) return watch(e, l->reg);
                if (e.kind == Expr::Kind::Assign) return assign(e);
                const u16 t = temp();
                into(e, t);
                m_f.next = static_cast<u16>(t + 1);
                return t;
            }

            u16 watch(const Expr& e, u16 value)
            {
                if (m_watched && e.watch >= 0) emit(Op::Watch, static_cast<u16>(m_firstWatch + static_cast<u32>(e.watch)), value);
                return value;
            }

            void unknown(const Expr& e, u16 dst, const std::string& what)
            {
                if (!m_lenient) fail(e.line, what);
                emit(Op::Error, constant(Value(what)));
                emit(Op::Move, dst, constant({}));
            }

            void loadName(const Expr& e, u16 dst)
            {
                if (const Local* l = local(e.name)) { if (l->reg != dst) emit(Op::Move, dst, l->reg); return; }
                if (const auto v = m_p.variableIndex.find(e.name); v != m_p.variableIndex.end()) { emit(Op::GetVar, dst, static_cast<u16>(v->second)); return; }
                if (const FieldInfo* f = property(e.name)) { emit(Op::ReadProp, dst, fieldRef(nullptr, *f)); return; }
                if (e.name == "self") { emit(Op::Self, dst); return; }
                if (e.name == "sender") { emit(Op::Sender, dst); return; }
                if (e.name == "pi") { emit(Op::Move, dst, constant(Value(3.14159265358979323846))); return; }
                if (const i32 p = part(e.name, e.line); p >= 0) { emit(Op::Part, dst, static_cast<u16>(p)); return; }
                if (component(e.name)) fail(e.line, std::format("'{}' is a component: use one of its fields, or has(\"{}\")", e.name, e.name));
                if (findNative(e.name) >= 0 || m_p.functions.contains(e.name)) fail(e.line, std::format("'{}' is a function: call it with ()", e.name));
                unknown(e, dst, std::format("there is no variable '{}'", e.name));
            }

            // Arguments go into the registers from the next free one on, where the called function finds them.
            void arguments(const std::vector<ExprPtr>& args)
            {
                for (const ExprPtr& a : args)
                {
                    const u16 r = temp();
                    into(*a, r);
                    m_f.next = static_cast<u16>(r + 1);
                }
            }

            // Calls leave their result where the arguments began: in dst when that is the last register in use.
            u16 callBase(u16 dst)
            {
                if (dst + 1 == m_f.next) m_f.next = dst;
                m_f.most = (std::max)(m_f.most, static_cast<u16>(m_f.next + 1));
                return m_f.next;
            }

            void nativeCall(i32 native, const Expr& e, u16 dst, bool hasObject)
            {
                const Native& n = natives()[static_cast<usize>(native)];
                const u16 base = callBase(dst);
                if (hasObject) { (void)temp(); into(*e.lhs, base); m_f.next = static_cast<u16>(base + 1); }
                else if (n.entity) emit(Op::Self, temp());
                arguments(e.args);
                const usize given = e.args.size() + (hasObject && !n.entity ? 1 : 0);
                if (given < n.minArgs || (given > n.maxArgs && !m_lenient)) fail(e.line, std::format("{} takes {}: {}", n.name, n.minArgs == n.maxArgs ? std::format("{} values", n.minArgs) : std::format("{} to {} values", n.minArgs, n.maxArgs), n.help));
                emit(Op::Native, base, static_cast<u16>(native), static_cast<u16>(given));
                m_f.next = base;
                if (dst != base) emit(Op::Move, dst, base);
            }

            void ownCall(u32 target, const Expr& e, u16 dst)
            {
                const Code& f = m_p.codes[target];
                if (e.args.size() > f.params && !m_lenient) fail(e.line, std::format("'{}' takes {} values, not {}", f.name, f.params, e.args.size()));
                const u16 base = callBase(dst);
                arguments(e.args);
                emit(Op::Call, base, static_cast<u16>(target), static_cast<u16>(e.args.size()));
                m_f.next = base;
                if (dst != base) emit(Op::Move, dst, base);
            }

            void call(const Expr& e, u16 dst)
            {
                if (e.kind == Expr::Kind::CallSuper)
                {
                    if (!m_cls) fail(e.line, "super only works in the script of a class");
                    if (m_f.event.empty()) fail(e.line, "super(...) only works in an event; a function is super.name(...)");
                    const u16 base = callBase(dst);
                    arguments(e.args);
                    emit(Op::Super, base, name(m_f.event), static_cast<u16>(e.args.size()));
                    m_f.next = base;
                    emit(Op::Move, dst, constant({}));
                    return;
                }
                if (e.kind == Expr::Kind::Call)
                {
                    if (const auto f = m_p.functions.find(e.name); f != m_p.functions.end()) return ownCall(f->second, e, dst);
                    if (const i32 n = findNative(e.name); n >= 0) return nativeCall(n, e, dst, false);
                    return unknown(e, dst, std::format("there is no function '{}'", e.name));
                }
                if (!e.lhs)  // super.name(...)
                {
                    for (i32 l = static_cast<i32>(m_layer) - 1; l >= 0; --l)
                        if (const auto f = m_functions[static_cast<usize>(l)].find(e.name); f != m_functions[static_cast<usize>(l)].end()) return ownCall(f->second, e, dst);
                    fail(e.line, std::format("no script of a parent class has a function '{}'", e.name));
                }
                if (e.lhs->kind == Expr::Kind::Name && e.lhs->name == "self" && !local("self"))
                    if (const auto f = m_p.functions.find(e.name); f != m_p.functions.end()) return ownCall(f->second, e, dst);
                if (const i32 n = findNative(e.name); n >= 0) return nativeCall(n, e, dst, true);
                const u16 base = callBase(dst);
                (void)temp();
                into(*e.lhs, base);
                m_f.next = static_cast<u16>(base + 1);
                arguments(e.args);
                emit(Op::Method, base, name(e.name), static_cast<u16>(e.args.size()));
                m_f.next = base;
                if (dst != base) emit(Op::Move, dst, base);
            }

            // dst is only written when everything the value is made of has been read.
            void into(const Expr& e, u16 dst)
            {
                m_f.line = e.line;
                const u16 mark = m_f.next;
                switch (e.kind)
                {
                    case Expr::Kind::Literal: emit(Op::Move, dst, constant(e.literal)); break;
                    case Expr::Kind::Name: loadName(e, dst); break;
                    case Expr::Kind::List:
                    {
                        const u16 base = temp();
                        m_f.next = base;
                        arguments(e.args);
                        emit(Op::List, dst, base, static_cast<u16>(e.args.size()));
                        break;
                    }
                    case Expr::Kind::Unary:
                    {
                        const u16 v = operand(*e.rhs);
                        emit(e.op == Tok::Bang ? Op::Not : Op::Neg, dst, v);
                        break;
                    }
                    case Expr::Kind::Binary:
                    {
                        if (e.op == Tok::And || e.op == Tok::Or)
                        {
                            const u16 t = temp();
                            into(*e.lhs, t);
                            const usize skip = emit(e.op == Tok::And ? Op::JumpIfNot : Op::JumpIf, t);
                            into(*e.rhs, t);
                            land(skip);
                            emit(Op::Truth, dst, t);
                            break;
                        }
                        u16 a = operand(*e.lhs);
                        if (!(a & kConstant) && a < mark && assigns(*e.rhs)) { const u16 t = temp(); emit(Op::Move, t, a); a = t; }
                        const u16 b = operand(*e.rhs);
                        m_f.line = e.line;
                        switch (e.op)
                        {
                            case Tok::Plus:    emit(Op::Add, dst, a, b); break;
                            case Tok::Minus:   emit(Op::Sub, dst, a, b); break;
                            case Tok::Star:    emit(Op::Mul, dst, a, b); break;
                            case Tok::Slash:   emit(Op::Div, dst, a, b); break;
                            case Tok::Percent: emit(Op::Mod, dst, a, b); break;
                            case Tok::Eq:      emit(Op::Eq, dst, a, b); break;
                            case Tok::Neq:     emit(Op::Neq, dst, a, b); break;
                            case Tok::Lt:      emit(Op::Lt, dst, a, b); break;
                            case Tok::Le:      emit(Op::Le, dst, a, b); break;
                            case Tok::Gt:      emit(Op::Lt, dst, b, a); break;
                            default:           emit(Op::Le, dst, b, a); break;
                        }
                        break;
                    }
                    case Expr::Kind::Choose:
                    {
                        const u16 t = temp();
                        const usize other = emit(Op::JumpIfNot, operand(*e.cond));
                        into(*e.lhs, t);
                        const usize end = emit(Op::Jump);
                        land(other);
                        into(*e.rhs, t);
                        land(end);
                        emit(Op::Move, dst, t);
                        break;
                    }
                    case Expr::Kind::Member:
                    {
                        if (const auto f = fieldAccess(e)) { emit(Op::GetField, dst, f->entity, f->field); break; }
                        if (e.name == "x" || e.name == "y" || e.name == "z")
                            if (const auto f = fieldAccess(*e.lhs)) { emit(Op::GetField, dst, f->entity, f->field, static_cast<u8>(e.name[0] - 'x' + 1)); break; }
                        if (component(e.name)) fail(e.line, std::format("'{}' is a component: use one of its fields, or has(\"{}\")", e.name, e.name));
                        const u16 o = operand(*e.lhs);
                        emit(Op::GetMember, dst, o, name(e.name));
                        break;
                    }
                    case Expr::Kind::Index:
                    {
                        const u16 o = operand(*e.lhs);
                        const u16 i = operand(*e.rhs);
                        emit(Op::GetIndex, dst, o, i);
                        break;
                    }
                    case Expr::Kind::Call: case Expr::Kind::CallMember: case Expr::Kind::CallSuper: call(e, dst); break;
                    case Expr::Kind::Assign: { const u16 v = assign(e); if (v != dst) emit(Op::Move, dst, v); break; }
                }
                m_f.next = mark;
                (void)watch(e, dst);
            }

            // ---- assignments ----
            Place place(const Expr& e)
            {
                Place p;
                if (e.kind == Expr::Kind::Name)
                {
                    if (const Local* l = local(e.name)) { p.object = l->reg; return p; }
                    if (const auto v = m_p.variableIndex.find(e.name); v != m_p.variableIndex.end()) { p.kind = Place::Kind::Var; p.object = static_cast<u16>(v->second); return p; }
                    if (const FieldInfo* f = property(e.name)) { p.kind = Place::Kind::Prop; p.object = fieldRef(nullptr, *f); return p; }
                    fail(e.line, std::format("there is no variable '{}'; make one with 'var {} = ...'", e.name, e.name));
                }
                if (e.kind == Expr::Kind::Index)
                {
                    p.kind   = Place::Kind::Index;
                    p.object = operand(*e.lhs);
                    p.item   = operand(*e.rhs);
                    return p;
                }
                if (const auto f = fieldAccess(e)) { p.kind = Place::Kind::Field; p.object = f->entity; p.item = f->field; return p; }
                const bool axis = e.name == "x" || e.name == "y" || e.name == "z";
                if (axis)
                {
                    if (const auto f = fieldAccess(*e.lhs))
                    {
                        p.kind = Place::Kind::Field;
                        p.object = f->entity;
                        p.item   = f->field;
                        p.axis   = static_cast<u8>(e.name[0] - 'x' + 1);
                        return p;
                    }
                }
                p.kind = Place::Kind::Member;
                p.item = name(e.name);
                const Expr::Kind of = e.lhs->kind;
                if (axis && (of == Expr::Kind::Member || of == Expr::Kind::Index || (of == Expr::Kind::Name && (local(e.lhs->name) || m_p.variableIndex.contains(e.lhs->name) || property(e.lhs->name)))))
                {
                    p.of = std::make_unique<Place>(place(*e.lhs));
                    if (p.of->kind == Place::Kind::Local) { p.object = p.of->object; p.of.reset(); }  // changed where it is
                    else { p.object = temp(); load(*p.of, p.object); }
                    return p;
                }
                p.object = temp();
                into(*e.lhs, p.object);
                return p;
            }

            void load(const Place& p, u16 dst)
            {
                switch (p.kind)
                {
                    case Place::Kind::Local:  emit(Op::Move, dst, p.object); break;
                    case Place::Kind::Var:    emit(Op::GetVar, dst, p.object); break;
                    case Place::Kind::Prop:   emit(Op::ReadProp, dst, p.object); break;
                    case Place::Kind::Field:  emit(Op::GetField, dst, p.object, p.item, p.axis); break;
                    case Place::Kind::Member: emit(Op::GetMember, dst, p.object, p.item); break;
                    case Place::Kind::Index:  emit(Op::GetIndex, dst, p.object, p.item); break;
                }
            }

            void store(const Place& p, u16 v)
            {
                switch (p.kind)
                {
                    case Place::Kind::Local:  if (p.object != v) emit(Op::Move, p.object, v); break;
                    case Place::Kind::Var:    emit(Op::SetVar, p.object, v); break;
                    case Place::Kind::Prop:   emit(Op::WriteProp, p.object, v); break;
                    case Place::Kind::Field:  emit(Op::SetField, p.object, v, p.item, p.axis); break;
                    case Place::Kind::Member:
                        emit(Op::SetMember, p.object, v, p.item);
                        if (p.of) store(*p.of, p.object);
                        break;
                    case Place::Kind::Index:  emit(Op::SetIndex, p.object, p.item, v); break;
                }
            }

            u16 assign(const Expr& e)
            {
                m_f.line = e.line;
                if (e.op == Tok::Assign)
                {
                    // The most common ones without a copy.
                    const bool plain = e.rhs->kind == Expr::Kind::Unary || e.rhs->kind == Expr::Kind::Name || (e.rhs->kind == Expr::Kind::Binary && e.rhs->op != Tok::And && e.rhs->op != Tok::Or);
                    if (e.lhs->kind == Expr::Kind::Name && plain)
                        if (const Local* l = local(e.lhs->name)) { const u16 r = l->reg; into(*e.rhs, r); return r; }
                    const Place p = place(*e.lhs);
                    const u16 v = operand(*e.rhs);
                    m_f.line = e.line;
                    store(p, v);
                    return v;
                }
                const Op op = e.op == Tok::PlusAssign ? Op::Add : (e.op == Tok::MinusAssign ? Op::Sub : (e.op == Tok::StarAssign ? Op::Mul : Op::Div));
                const Place p = place(*e.lhs);
                if (p.kind == Place::Kind::Field && !p.axis && (op == Op::Add || op == Op::Sub) && m_p.fields[p.item].field.type == FieldType::DVec3)
                {
                    const u16 v = operand(*e.rhs);
                    emit(Op::AddField, p.object, v, p.item, op == Op::Sub ? 1 : 0);
                    return v;
                }
                if (p.kind == Place::Kind::Local) { const u16 v = operand(*e.rhs); emit(op, p.object, p.object, v); return p.object; }
                const u16 t = temp();
                load(p, t);
                const u16 v = operand(*e.rhs);
                m_f.line = e.line;
                emit(op, t, t, v);
                store(p, t);
                return t;
            }

            // ---- statements ----
            // Temporaries of a statement end with it; variables end with their block.
            void release(usize locals)
            {
                m_f.locals.resize(locals);
                m_f.next = locals ? static_cast<u16>(m_f.locals.back().reg + 1) : 0;
            }
            void endStatement() { m_f.next = m_f.locals.empty() ? 0 : static_cast<u16>(m_f.locals.back().reg + 1); }

            void loopBody(const Stmt& body)
            {
                m_f.loops.emplace_back();
                branch(body);
            }
            void endLoop(u16 next)
            {
                for (const usize j : m_f.loops.back().continues) code().code[j].b = next;
                for (const usize j : m_f.loops.back().breaks) land(j);
                m_f.loops.pop_back();
            }

            void timer(const Stmt& s)
            {
                const usize locals = m_f.locals.size();
                const u16 delay = declare("");
                into(*s.expr, delay);
                const u32 body = static_cast<u32>(m_p.codes.size());
                m_p.codes.push_back({ code().name, {}, {}, 0, 0, m_layer });
                emit(Op::Spawn, m_f.next, static_cast<u16>(body), s.kind == Stmt::Kind::Every ? 1 : 0);

                Frame outer = std::move(m_f);
                m_f = {};
                m_f.code   = body;
                m_f.locals = outer.locals;
                m_f.next   = m_f.most = outer.next;
                m_f.line   = s.line;
                m_f.event  = outer.event;
                const u16 start = here();
                emit(Op::Wait, delay, 0, 0, s.kind == Stmt::Kind::Every ? 1 : 0);
                if (s.kind == Stmt::Kind::Every)
                {
                    loopBody(*s.body);
                    const u16 again = here();
                    emit(Op::Jump, 0, start);
                    endLoop(again);
                }
                else statement(*s.body);
                finish(s.line);
                m_f = std::move(outer);
                release(locals);
            }

            void statement(const Stmt& s)
            {
                m_f.line = s.line;
                if (m_watched && s.node)
                {
                    emit(Op::Node, static_cast<u16>(m_p.nodes.size()));
                    m_p.nodes.push_back({ m_layer, s.line, {} });
                }
                switch (s.kind)
                {
                    case Stmt::Kind::Expr: (void)discard(*s.expr); break;
                    case Stmt::Kind::Var:
                    {
                        if (m_f.setup && m_f.locals.empty() && m_f.depth == 0)  // a variable of the script
                        {
                            if (!s.expr) break;
                            const u16 v = operand(*s.expr);
                            emit(Op::SetVar, static_cast<u16>(m_p.variableIndex.at(s.name)), v);
                            break;
                        }
                        const u16 r = temp();  // the value is computed before the name exists: var x = x
                        if (s.expr) into(*s.expr, r); else emit(Op::Move, r, constant({}));
                        m_f.locals.push_back({ s.name, r });
                        break;
                    }
                    case Stmt::Kind::Block:
                    {
                        const usize locals = m_f.locals.size();
                        ++m_f.depth;
                        for (const StmtPtr& x : s.block) statement(*x);
                        --m_f.depth;
                        release(locals);
                        break;
                    }
                    case Stmt::Kind::If:
                    {
                        const usize other = emit(Op::JumpIfNot, operand(*s.expr));
                        endStatement();
                        branch(*s.body);
                        if (!s.otherwise) { land(other); break; }
                        const usize end = emit(Op::Jump);
                        land(other);
                        branch(*s.otherwise);
                        land(end);
                        break;
                    }
                    case Stmt::Kind::While:
                    {
                        const u16 start = here();
                        const usize end = emit(Op::JumpIfNot, operand(*s.expr));
                        endStatement();
                        loopBody(*s.body);
                        emit(Op::Jump, 0, start);
                        land(end);
                        endLoop(start);
                        break;
                    }
                    case Stmt::Kind::For:
                    {
                        const usize locals = m_f.locals.size();
                        ++m_f.depth;
                        if (s.init) statement(*s.init);
                        const u16 start = here();
                        std::optional<usize> end;
                        if (s.expr) { end = emit(Op::JumpIfNot, operand(*s.expr)); endStatement(); }
                        loopBody(*s.body);
                        const u16 next = here();
                        if (s.step) (void)discard(*s.step);
                        endStatement();
                        emit(Op::Jump, 0, start);
                        if (end) land(*end);
                        endLoop(next);
                        --m_f.depth;
                        release(locals);
                        break;
                    }
                    case Stmt::Kind::ForIn:
                    {
                        const usize locals = m_f.locals.size();
                        const u16 list = temp();
                        into(*s.expr, list);
                        m_f.locals.push_back({ "", list });
                        emit(Op::Move, declare(""), constant(Value(0.0)));
                        (void)declare(s.name);
                        const u16 next = here();
                        const usize end = emit(Op::Iterate, list);
                        loopBody(*s.body);
                        emit(Op::Jump, 0, next);
                        land(end);
                        endLoop(next);
                        release(locals);
                        break;
                    }
                    case Stmt::Kind::Break: case Stmt::Kind::Continue:
                    {
                        if (m_f.loops.empty()) fail(s.line, "only a loop can be left like this");
                        const usize j = emit(Op::Jump);
                        (s.kind == Stmt::Kind::Break ? m_f.loops.back().breaks : m_f.loops.back().continues).push_back(j);
                        break;
                    }
                    case Stmt::Kind::Return: emit(Op::Return, s.expr ? operand(*s.expr) : constant({})); break;
                    case Stmt::Kind::Wait:
                        if (s.expr) emit(Op::Wait, operand(*s.expr));
                        else emit(Op::Wait, 0, 0, 0, 2);
                        break;
                    case Stmt::Kind::WaitUntil:
                    {
                        const u16 start = here();
                        const usize done = emit(Op::JumpIf, operand(*s.expr));
                        emit(Op::Wait, 0, 0, 0, 2);
                        emit(Op::Jump, 0, start);
                        land(done);
                        break;
                    }
                    case Stmt::Kind::After: case Stmt::Kind::Every: timer(s); break;
                    case Stmt::Kind::Send:
                    {
                        if (s.args.size() > 4) fail(s.line, "a message has at most 4 values");
                        const u16 base = temp();
                        if (s.target) into(*s.target, base); else emit(Op::Move, base, constant({}));
                        m_f.next = static_cast<u16>(base + 1);
                        arguments(s.args);
                        const u16 delay = temp();
                        if (s.expr) into(*s.expr, delay); else emit(Op::Move, delay, constant(Value(0.0)));
                        m_f.line = s.line;
                        emit(Op::Send, base, name(s.name), static_cast<u16>(s.args.size()), s.target ? 1 : 0);
                        break;
                    }
                }
                endStatement();
            }

            // Also without { } it ends its own variables.
            void branch(const Stmt& s)
            {
                const usize locals = m_f.locals.size();
                ++m_f.depth;
                statement(s);
                --m_f.depth;
                release(locals);
            }

            u16 discard(const Expr& e)
            {
                if (e.kind == Expr::Kind::Assign) return assign(e);
                const u16 t = temp();
                into(e, t);
                return t;
            }

            Program& m_p;
            const entity::EntityClass* m_cls;
            std::vector<std::pair<std::string, std::string>> m_parts;  // id, path
            std::vector<std::unordered_map<std::string, u32>> m_functions;  // per layer
            std::string m_where;
            u16 m_layer{ 0 };
            bool m_lenient{ false }, m_graph{ false }, m_watched{ false };
            u32 m_firstWatch{ 0 };
            Frame m_f;
        };
    }

    std::shared_ptr<const Program> compileProgram(const std::vector<ScriptSource>& sources, const entity::EntityClass* cls, std::string& error, bool watched)
    {
        std::vector<Script> scripts(sources.size());
        for (usize i = 0; i < sources.size(); ++i)
        {
            if (parseScript(*sources[i].text, scripts[i], error)) continue;
            if (!sources[i].path.empty()) error = sources[i].path + ": " + error;
            return nullptr;
        }
        auto program = std::make_shared<Program>();
        if (cls) program->properties = cls->properties;
        try { Compiler(*program, cls, watched).run(scripts, sources); }
        catch (const Failure& f) { error = f.text; return nullptr; }
        return program;
    }
}
