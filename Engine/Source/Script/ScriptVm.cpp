#include "ScriptVm.h"
#include "ScriptNatives.h"
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Script/LogicGraph.h>
#include <Acheron/Script/ScriptLogic.h>
#include <Acheron/World/Scene.h>
#include <algorithm>
#include <cmath>
#include <format>
#include <limits>

namespace acheron::script
{
    using ecs::EntityId;
    using reflect::FieldInfo;
    using reflect::FieldType;

    namespace
    {
        constexpr u32 kMaxFrames = 64;         // calls within calls
        constexpr u32 kMaxNested = 32;         // of these through other entities: each needs a piece of the C++ stack
        constexpr u32 kMaxSteps  = 1'000'000;  // jumps back and calls of one run
        constexpr usize kMaxWaiting = 1024;
        constexpr f64 kNever = std::numeric_limits<f64>::infinity();
        u32 g_nested = 0;

        std::vector<std::unique_ptr<Fiber>>& freeFibers()
        {
            static std::vector<std::unique_ptr<Fiber>> s;
            return s;
        }

        std::unique_ptr<Fiber> takeFiber()
        {
            auto& pool = freeFibers();
            if (pool.empty()) return std::make_unique<Fiber>();
            std::unique_ptr<Fiber> f = std::move(pool.back());
            pool.pop_back();
            return f;
        }

        void giveBack(std::unique_ptr<Fiber> f)
        {
            f->frames.clear();
            f->sender    = ecs::kNullEntity;
            f->nextFrame = false;
            f->stoppable = true;
            f->task      = 0;
            f->taskItself = false;
            f->outlives   = false;
            if (freeFibers().size() < 256) freeFibers().push_back(std::move(f));
        }

        void enter(Fiber& f, const Code& code, u32 base, u32 args)
        {
            const usize need = static_cast<usize>(base) + code.registers;
            if (f.registers.size() < need) f.registers.resize((std::max)(need, f.registers.size() * 2));
            for (usize i = base + (std::min)(args, static_cast<u32>(code.params)); i < need; ++i) f.registers[i] = Value{};
            f.frames.push_back({ &code, 0, base });
        }

        const char* fieldKind(const FieldInfo& f)
        {
            if (f.isArray) return "a list";
            switch (f.type)
            {
                case FieldType::Bool: return "a bool";
                case FieldType::Int: case FieldType::UInt: case FieldType::Float: return "a number";
                case FieldType::Vec3: case FieldType::Color: case FieldType::Rotation: case FieldType::DVec3: return "a vec3";
                case FieldType::String: return "a string";
                case FieldType::Enum: return "one of its names";
                case FieldType::Asset: return "an asset or its path";
                case FieldType::Entity: return "an entity";
            }
            return "";
        }

        Value readValue(const ScriptHost& host, const FieldRef& ref, const void* v)
        {
            switch (ref.field.type)
            {
                case FieldType::Bool:     return *static_cast<const bool*>(v);
                case FieldType::Int:      return *static_cast<const i32*>(v);
                case FieldType::UInt:     return *static_cast<const u32*>(v);
                case FieldType::Float:    return *static_cast<const f32*>(v);
                case FieldType::Vec3:
                case FieldType::Color:    return *static_cast<const Vec3*>(v);
                case FieldType::DVec3:    return static_cast<const DVec3*>(v)->toFloat();
                case FieldType::Rotation: return static_cast<const Quat*>(v)->toEulerDegrees();
                case FieldType::String:   return *static_cast<const std::string*>(v);
                case FieldType::Asset:    return Value::asset(static_cast<const reflect::AssetRef*>(v)->id);
                case FieldType::Entity:   return host.scene->find(*static_cast<const reflect::EntityRef*>(v));
                case FieldType::Enum:
                {
                    const i32 e = *static_cast<const i32*>(v);
                    return e >= 0 && static_cast<usize>(e) < ref.enumValues.size() ? ref.enumValues[static_cast<usize>(e)] : Value(e);
                }
            }
            return {};
        }

        bool writeValue(const ScriptHost& host, const FieldRef& ref, void* to, const Value& v)
        {
            const bool number = v.kind() == ValueKind::Number || v.kind() == ValueKind::Bool;
            switch (ref.field.type)
            {
                case FieldType::Bool:  *static_cast<bool*>(to) = v.truthy(); return number;
                case FieldType::Int:   if (number) *static_cast<i32*>(to) = static_cast<i32>(std::clamp(v.toNumber(), -2147483648.0, 2147483647.0)); return number;
                case FieldType::UInt:  if (number) *static_cast<u32*>(to) = static_cast<u32>(std::clamp(v.toNumber(), 0.0, 4294967295.0)); return number;
                case FieldType::Float: if (number) *static_cast<f32*>(to) = static_cast<f32>(v.toNumber()); return number;
                case FieldType::Vec3: case FieldType::Color: case FieldType::DVec3: case FieldType::Rotation:
                    if (v.kind() != ValueKind::Vec3 && !number) return false;
                    if (ref.field.type == FieldType::DVec3) *static_cast<DVec3*>(to) = v.toVec3();
                    else if (ref.field.type == FieldType::Rotation) *static_cast<Quat*>(to) = Quat::fromEulerDegrees(v.toVec3());
                    else *static_cast<Vec3*>(to) = v.toVec3();
                    return true;
                case FieldType::String:
                    if (v.isString()) *static_cast<std::string*>(to) = v.string(); else *static_cast<std::string*>(to) = v.toString();
                    return true;
                case FieldType::Asset:
                {
                    auto& a = *static_cast<reflect::AssetRef*>(to);
                    if (v.isNil()) a.id = 0;
                    else if (v.kind() == ValueKind::Asset) a.id = v.assetId();
                    else if (v.isString() && host.assets) a.id = host.assets->resolve(v.string(), ref.field.assetKind);
                    else return false;
                    return true;
                }
                case FieldType::Entity:
                    if (!v.isNil() && v.kind() != ValueKind::Entity) return false;
                    static_cast<reflect::EntityRef*>(to)->uuid = host.scene->isValid(v.toEntity()) ? host.scene->uuid(v.toEntity()) : 0;
                    return true;
                case FieldType::Enum:
                    if (number) { *static_cast<i32*>(to) = static_cast<i32>(v.toNumber()); return true; }
                    for (usize i = 0; i < ref.enumValues.size(); ++i) if (ref.enumValues[i] == v) { *static_cast<i32*>(to) = static_cast<i32>(i); return true; }
                    return false;
            }
            return false;
        }

        void setNumber(Value& to, f64 v) { to = Value(v); }

        // Everything but two numbers.
        Value arithmetic(Op op, const Value& l, const Value& r)
        {
            if (op == Op::Add && (l.isString() || r.isString())) return Value(l.toString() + r.toString());
            if (l.kind() == ValueKind::Vec3 || r.kind() == ValueKind::Vec3)
            {
                const Vec3 a = l.toVec3(), b = r.toVec3();
                const auto over = [](f32 x, f32 y) { return y != 0.0f ? x / y : 0.0f; };
                switch (op)
                {
                    case Op::Add: return a + b;
                    case Op::Sub: return a - b;
                    case Op::Mul: return a * b;
                    case Op::Div: return Vec3{ over(a.x, b.x), over(a.y, b.y), over(a.z, b.z) };
                    default: break;
                }
            }
            const f64 a = l.toNumber(), b = r.toNumber();
            switch (op)
            {
                case Op::Add: return a + b;
                case Op::Sub: return a - b;
                case Op::Mul: return a * b;
                case Op::Div: return std::abs(b) > 1e-12 ? a / b : 0.0;
                default:      return std::abs(b) > 1e-12 ? std::fmod(a, b) : 0.0;
            }
        }
    }

    ScriptStats& scriptStats() { static ScriptStats s; return s; }

    Value readField(const ScriptHost& host, const FieldRef& ref, const void* object)
    {
        const void* v = static_cast<const u8*>(object) + ref.field.offset;
        if (!ref.field.isArray) return readValue(host, ref, v);
        FieldRef element = ref;
        element.field = reflect::elementOf(ref.field);
        std::vector<Value> items(reflect::arraySize(ref.field, v));
        for (usize i = 0; i < items.size(); ++i) items[i] = readValue(host, element, reflect::arrayAt(ref.field, const_cast<void*>(v), i));
        return Value::list(std::move(items));
    }

    bool writeField(const ScriptHost& host, const FieldRef& ref, void* object, const Value& value)
    {
        void* to = static_cast<u8*>(object) + ref.field.offset;
        if (!ref.field.isArray) return writeValue(host, ref, to, value);
        if (value.kind() != ValueKind::List) return false;
        FieldRef element = ref;
        element.field = reflect::elementOf(ref.field);
        const std::vector<Value>& items = value.items();
        reflect::arrayResize(ref.field, to, items.size());
        for (usize i = 0; i < items.size(); ++i) if (!writeValue(host, element, reflect::arrayAt(ref.field, to, i), items[i])) return false;
        return true;
    }

    entity::MessageValue toMessage(const ScriptHost& host, const Value& v)
    {
        switch (v.kind())
        {
            case ValueKind::Bool:   return v.boolean();
            case ValueKind::Number:
                if (v.number() == std::floor(v.number()) && std::abs(v.number()) < 2147483647.0) return static_cast<i32>(v.number());
                return static_cast<f32>(v.number());
            case ValueKind::Vec3:   return v.vec3();
            case ValueKind::String: return v.string();
            case ValueKind::Entity: return reflect::EntityRef{ host.scene->isValid(v.toEntity()) ? host.scene->uuid(v.toEntity()) : 0 };
            case ValueKind::Asset:  return reflect::AssetRef{ v.assetId() };
            default: return std::monostate{};
        }
    }

    Value fromMessage(const ScriptHost& host, const entity::MessageValue& v)
    {
        return std::visit([&](const auto& x) -> Value {
            using T = std::decay_t<decltype(x)>;
            if constexpr (std::is_same_v<T, std::monostate>) return {};
            else if constexpr (std::is_same_v<T, DVec3>) return x.toFloat();
            else if constexpr (std::is_same_v<T, reflect::EntityRef>) return host.scene->find(x);
            else if constexpr (std::is_same_v<T, reflect::AssetRef>) return Value::asset(x.id);
            else return Value(x);
        }, v);
    }

    // ---- instance -------------------------------------------------------------------------------------------------------
    ScriptInstance::ScriptInstance(std::shared_ptr<const Program> program, EntityId self)
        : below(program->layers.size(), nullptr), m_program(std::move(program)), m_self(self), m_variables(m_program->variables.size()),
          m_parts(m_program->parts.size(), ecs::kNullEntity), m_nextDue(kNever),
          m_nodeTimes(m_program->nodes.size(), -1e30), m_watched(m_program->watches.size()) {}

    ScriptInstance::~ScriptInstance() { dropWaiting(); }

    void ScriptInstance::dropWaiting()
    {
        for (auto& f : m_waiting) giveBack(std::move(f));
        m_waiting.clear();
        m_nextDue = kNever;
    }

    void ScriptInstance::setup(ScriptHost& host)
    {
        for (const Layer& l : m_program->layers) if (l.setup >= 0) (void)run(host, static_cast<u32>(l.setup), {});
    }

    void ScriptInstance::adopt(ScriptInstance& before)
    {
        for (const auto& [name, i] : m_program->variableIndex) if (Value* v = before.variable(name)) m_variables[i] = *v;
        random = before.random;
        m_lost = before.m_lost || std::any_of(before.m_waiting.begin(), before.m_waiting.end(), [](const auto& f) { return f->task == 0 || f->outlives; });  // tasks begin again by themselves
    }

    Value* ScriptInstance::variable(std::string_view name)
    {
        const auto it = m_program->variableIndex.find(std::string(name));
        return it == m_program->variableIndex.end() ? nullptr : &m_variables[it->second];
    }

    EntityId ScriptInstance::part(ScriptHost& host, std::string_view path) const
    {
        return entity::ClassLibrary::part(*host.scene, m_self, path);
    }

    void ScriptInstance::fail(const ScriptHost& host, const Code& code, u32 at, const std::string& what)
    {
        const u32 line = at < code.lines.size() ? code.lines[at] : 0;
        const bool graph = m_program->layers[code.layer].graph;
        m_error = std::format("{} {}: {}", graph ? "Node" : "Line", line, what);
        if (host.quiet) return;
        ++scriptStats().errors;
        const u64 key = (static_cast<u64>(&code - m_program->codes.data()) << 32) | line;
        if (!m_program->told.insert(key).second) return;
        const std::string& path = m_program->layers[code.layer].path;
        ACH_LOG_WARN("Script", "{}{}({}) in {}: {}", path, graph ? " node " : (path.empty() ? "line " : ""), line, host.scene->isValid(m_self) ? host.scene->name(m_self) : "?", what);
    }

    bool ScriptInstance::run(ScriptHost& host, u32 code, std::span<const Value> args, EntityId sender, Value* result)
    {
        const Code& c = m_program->codes[code];
        if (g_nested >= kMaxNested) { fail(host, c, 0, "call depth limit: entities keep calling each other"); return false; }
        std::unique_ptr<Fiber> f = takeFiber();
        f->sender = sender;
        f->due    = host.time;
        f->stoppable = result == nullptr;
        if (f->registers.size() < args.size()) f->registers.resize(args.size() + 16);
        std::copy(args.begin(), args.end(), f->registers.begin());
        enter(*f, c, 0, static_cast<u32>(args.size()));
        Value out;
        ++g_nested;
        const Outcome o = execute(host, *f, out);
        --g_nested;
        ++scriptStats().runs;
        if (o == Outcome::Waiting) keep(std::move(f));
        else giveBack(std::move(f));
        if (result) *result = std::move(out);
        return o != Outcome::Failed;
    }

    void ScriptInstance::finish(std::unique_ptr<Fiber> f, Outcome o, const Value& result)
    {
        const bool ended = f->task != 0 && f->task != m_task;  // meanwhile
        if (o == Outcome::Waiting && (!ended || f->outlives)) { keep(std::move(f)); return; }
        if (f->taskItself && !ended)
            m_taskState = o != Outcome::Done || (result.kind() == ValueKind::Bool && !result.boolean()) ? entity::TaskState::Failed : entity::TaskState::Done;
        giveBack(std::move(f));
    }

    void ScriptInstance::beginTask(ScriptHost& host, u32 code, std::span<const Value> args)
    {
        endTask();
        m_taskState = entity::TaskState::Running;
        const Code& c = m_program->codes[code];
        std::unique_ptr<Fiber> f = takeFiber();
        f->due  = host.time;
        f->task = m_task;
        f->taskItself = true;
        if (f->registers.size() < args.size()) f->registers.resize(args.size() + 16);
        std::copy(args.begin(), args.end(), f->registers.begin());
        enter(*f, c, 0, static_cast<u32>(args.size()));
        Value out;
        ++g_nested;
        const Outcome o = execute(host, *f, out);
        --g_nested;
        ++scriptStats().runs;
        finish(std::move(f), o, out);
    }

    void ScriptInstance::endTask()
    {
        ++m_task;
        m_taskState = entity::TaskState::None;
        for (auto& f : m_waiting) if (f && f->task != 0 && !f->outlives) giveBack(std::move(f));
        std::erase(m_waiting, nullptr);
        m_nextDue = kNever;
        for (const auto& f : m_waiting) m_nextDue = (std::min)(m_nextDue, f->due);
    }

    void ScriptInstance::keep(std::unique_ptr<Fiber> f)
    {
        if (m_waiting.size() >= kMaxWaiting)
        {
            if (m_error.empty()) m_error = "too many handlers wait at the same time";
            giveBack(std::move(f));
            return;
        }
        m_nextDue = (std::min)(m_nextDue, f->due);
        m_waiting.push_back(std::move(f));
    }

    void ScriptInstance::resume(ScriptHost& host)
    {
        // What waits again, or begins to wait meanwhile, is for later.
        std::vector<std::unique_ptr<Fiber>> due;
        for (auto& f : m_waiting) if (f->due <= host.time) due.push_back(std::move(f));
        std::erase(m_waiting, nullptr);
        std::stable_sort(due.begin(), due.end(), [](const auto& a, const auto& b) { return a->due < b->due; });
        m_nextDue = kNever;
        for (const auto& f : m_waiting) m_nextDue = (std::min)(m_nextDue, f->due);
        for (auto& f : due)
        {
            Value out;
            if (f->nextFrame) f->due = host.time;
            f->nextFrame = false;
            ++g_nested;
            const Outcome o = execute(host, *f, out);
            --g_nested;
            ++scriptStats().runs;
            finish(std::move(f), o, out);
        }
    }

    bool ScriptInstance::stopsAt(const ScriptHost& host, u32 node, bool suspended) const
    {
        ScriptDebugger& d = scriptDebugger();
        const Program::NodeRef& n = m_program->nodes[node];
        const std::string& path = m_program->layers[n.layer].path;
        const bool stepped = d.step && d.stepIn == m_self;
        if (!host.runtime || (!stepped && !d.breakpoints.contains(std::pair{ path, n.node }))) return false;
        if (stepped) d.step = false;
        d.stops.push_back({ m_self, path, n.node, suspended });
        return suspended;
    }

    // ---- the machine ----------------------------------------------------------------------------------------------------
    ScriptInstance::Outcome ScriptInstance::execute(ScriptHost& host, Fiber& f, Value& result)
    {
        world::Scene& scene = *host.scene;
        const Program& p = *m_program;
        const Code* code = nullptr;
        const Instr* at = nullptr;
        Value* r = nullptr;
        u32 steps = 0;
        u64 count = 0;
        const auto enterFrame = [&] {
            const Fiber::Frame& top = f.frames.back();
            code = top.code;
            at   = code->code.data() + top.at;
            r    = f.registers.data() + top.base;
        };
        const auto k = [&](u16 i) -> const Value& { return i & kConstant ? p.constants[i & 0x7FFF] : r[i]; };
        const auto failed = [&](const std::string& what) {
            scriptStats().instructions += count;
            fail(host, *code, static_cast<u32>(at - code->code.data()) - 1, what);
            return Outcome::Failed;
        };
        // The component or the properties a field lies in; null with the reason in `why`.
        std::string why;
        const auto object = [&](const FieldRef& ref, EntityId e) -> void* {
            if (!scene.isValid(e)) { why = "there is no entity (nil) to take a value from"; return nullptr; }
            if (ref.type)
            {
                void* c = ref.type->get(scene.registry(), e);
                if (!c) why = std::format("{} has no {}", scene.name(e), ref.type->displayName);
                return c;
            }
            auto* i = scene.registry().tryGet<entity::ClassInstanceComponent>(e);
            if (!i || !i->values.type()) { why = "the entity is not of a class any more"; return nullptr; }
            return i->values.data();
        };
        // The class may have got other properties while this program, its last one that worked, still runs.
        FieldRef moved;
        const auto propertyRef = [&](const FieldRef& ref) -> const FieldRef* {
            const auto* i = scene.registry().tryGet<entity::ClassInstanceComponent>(m_self);
            if (!i || i->values.type() == p.properties.get()) return &ref;
            const FieldInfo* f = i->values.type() ? i->values.type()->field(ref.field.name) : nullptr;
            if (!f) { why = std::format("the class has no property '{}' any more", ref.field.name); return nullptr; }
            moved = makeFieldRef(nullptr, *f);
            return &moved;
        };
        enterFrame();
        for (;;)
        {
            const Instr i = *at++;
            ++count;
            switch (i.op)
            {
                case Op::Move:   r[i.a] = k(i.b); break;
                case Op::Self:   r[i.a] = Value(m_self); break;
                case Op::Sender: r[i.a] = Value(f.sender); break;
                case Op::GetVar: r[i.a] = m_variables[i.b]; break;
                case Op::SetVar: m_variables[i.a] = k(i.b); break;
                case Op::ReadProp:
                {
                    const FieldRef* ref = propertyRef(p.fields[i.b]);
                    const void* o = ref ? object(*ref, m_self) : nullptr;
                    if (!o) return failed(why);
                    r[i.a] = readField(host, *ref, o);
                    break;
                }
                case Op::WriteProp:
                {
                    const FieldRef* ref = propertyRef(p.fields[i.a]);
                    void* o = ref ? object(*ref, m_self) : nullptr;
                    if (!o) return failed(why);
                    if (!writeField(host, *ref, o, k(i.b)))
                        return failed(std::format("'{}' must be {}, not {}", ref->field.name, fieldKind(ref->field), kindName(k(i.b).kind())));
                    break;
                }
                case Op::GetField:
                {
                    const FieldRef& ref = p.fields[i.c];
                    const void* o = object(ref, i.b == kSelf ? m_self : k(i.b).toEntity());
                    if (!o) return failed(why);
                    if (i.flag == 0) { r[i.a] = readField(host, ref, o); break; }
                    if (ref.field.type == FieldType::DVec3) { r[i.a] = Value((&ref.field.ref<DVec3>(o).x)[i.flag - 1]); break; }
                    const Value v = readField(host, ref, o);
                    if (v.kind() != ValueKind::Vec3) return failed(std::format("'{}' has no x, y or z", ref.field.name));
                    const Vec3 xyz = v.vec3();
                    r[i.a] = Value((&xyz.x)[i.flag - 1]);
                    break;
                }
                case Op::SetField:
                case Op::AddField:
                {
                    const FieldRef& ref = p.fields[i.c];
                    void* o = object(ref, i.a == kSelf ? m_self : k(i.a).toEntity());
                    if (!o) return failed(why);
                    if (host.runtime && host.runtime->net) host.runtime->net->changed(i.a == kSelf ? m_self : k(i.a).toEntity());  // T25.8
                    const Value& v = k(i.b);
                    if (i.op == Op::AddField)
                    {
                        const DVec3 by = v.toVec3();
                        DVec3& to = ref.field.ref<DVec3>(o);
                        to = i.flag ? to - by : to + by;
                        break;
                    }
                    if (i.flag != 0 && ref.field.type == FieldType::DVec3) { (&ref.field.ref<DVec3>(o).x)[i.flag - 1] = v.toNumber(); break; }
                    bool ok = false;
                    if (i.flag != 0)
                    {
                        Value whole = readField(host, ref, o);
                        if (whole.kind() == ValueKind::Vec3)
                        {
                            whole.setAxis(i.flag - 1u, static_cast<f32>(v.toNumber()));
                            ok = writeField(host, ref, o, whole);
                        }
                    }
                    else ok = writeField(host, ref, o, v);
                    if (!ok) return failed(std::format("'{}' must be {}, not {}", ref.field.name, fieldKind(ref.field), kindName(v.kind())));
                    break;
                }
                case Op::GetMember:
                {
                    const Value& o = k(i.b);
                    const std::string& name = p.names[i.c];
                    if (o.kind() == ValueKind::Vec3)
                    {
                        const Vec3 v = o.vec3();
                        if (name == "x") { setNumber(r[i.a], v.x); break; }
                        if (name == "y") { setNumber(r[i.a], v.y); break; }
                        if (name == "z") { setNumber(r[i.a], v.z); break; }
                        if (name == "len") { setNumber(r[i.a], v.length()); break; }
                        return failed(std::format("a vec3 has no '{}'", name));
                    }
                    if (o.kind() == ValueKind::List && name == "count") { r[i.a] = Value(static_cast<f64>(o.items().size())); break; }
                    if (o.isString() && name == "count") { r[i.a] = Value(static_cast<f64>(o.string().size())); break; }
                    if (o.kind() != ValueKind::Entity) return failed(std::format("{} has no '{}'", kindName(o.kind()), name));
                    const EntityId e = o.toEntity();
                    if (!scene.isValid(e)) return failed(std::format("there is no entity (nil) to take '{}' from", name));
                    if (const auto* inst = scene.registry().tryGet<entity::ClassInstanceComponent>(e); inst && inst->values.type())
                    {
                        if (const FieldInfo* field = inst->values.type()->field(name)) { r[i.a] = readField(host, makeFieldRef(nullptr, *field), inst->values.data()); break; }
                    }
                    if (ScriptInstance* other = host.runtime ? instanceOf(*host.runtime, e) : nullptr)
                        if (const Value* v = other->variable(name)) { r[i.a] = Value(*v); break; }
                    return failed(std::format("{} has no '{}'", scene.name(e), name));
                }
                case Op::SetMember:
                {
                    Value& o = r[i.a];
                    const Value v = k(i.b);
                    const std::string& name = p.names[i.c];
                    if (o.kind() == ValueKind::Vec3)
                    {
                        if (name.size() != 1 || name[0] < 'x' || name[0] > 'z') return failed(std::format("a vec3 has no '{}'", name));
                        o.setAxis(static_cast<u32>(name[0] - 'x'), static_cast<f32>(v.toNumber()));
                        break;
                    }
                    if (o.kind() != ValueKind::Entity) return failed(std::format("{} has no '{}'", kindName(o.kind()), name));
                    const EntityId e = o.toEntity();
                    if (!scene.isValid(e)) return failed(std::format("there is no entity (nil) whose '{}' could be set", name));
                    auto* inst = scene.registry().tryGet<entity::ClassInstanceComponent>(e);
                    if (const FieldInfo* field = inst && inst->values.type() ? inst->values.type()->field(name) : nullptr)
                    {
                        if (!writeField(host, makeFieldRef(nullptr, *field), inst->values.data(), v)) return failed(std::format("'{}' must be {}, not {}", name, fieldKind(*field), kindName(v.kind())));
                        break;
                    }
                    ScriptInstance* other = host.runtime ? instanceOf(*host.runtime, e) : nullptr;
                    Value* var = other ? other->variable(name) : nullptr;
                    if (!var) return failed(std::format("{} has no '{}'", scene.name(e), name));
                    *var = v;
                    break;
                }
                case Op::GetIndex:
                {
                    const Value& o = k(i.b);
                    if (o.kind() != ValueKind::List) return failed(std::format("{} has no elements", kindName(o.kind())));
                    const f64 n = k(i.c).toNumber(-1.0);
                    if (!(n >= 0.0 && n < static_cast<f64>(o.items().size()))) return failed(std::format("the list has {} elements, there is no [{}]", o.items().size(), k(i.c).toString()));
                    r[i.a] = Value(o.items()[static_cast<usize>(n)]);
                    break;
                }
                case Op::SetIndex:
                {
                    const Value& o = k(i.a);
                    if (o.kind() != ValueKind::List) return failed(std::format("{} has no elements", kindName(o.kind())));
                    const f64 n = k(i.b).toNumber(-1.0);
                    if (!(n >= 0.0 && n < static_cast<f64>(o.items().size()))) return failed(std::format("the list has {} elements, there is no [{}]; use add()", o.items().size(), k(i.b).toString()));
                    o.items()[static_cast<usize>(n)] = k(i.c);
                    break;
                }
                case Op::Part:
                {
                    EntityId& e = m_parts[i.b];
                    if (!scene.isValid(e)) e = part(host, p.parts[i.b]);
                    r[i.a] = Value(e);
                    break;
                }
                case Op::List:
                {
                    std::vector<Value> items(r + i.b, r + i.b + i.c);
                    r[i.a] = Value::list(std::move(items));
                    break;
                }
                case Op::Add: { const Value &x = k(i.b), &y = k(i.c); if (x.isNumber() && y.isNumber()) setNumber(r[i.a], x.number() + y.number()); else r[i.a] = arithmetic(i.op, x, y); break; }
                case Op::Sub: { const Value &x = k(i.b), &y = k(i.c); if (x.isNumber() && y.isNumber()) setNumber(r[i.a], x.number() - y.number()); else r[i.a] = arithmetic(i.op, x, y); break; }
                case Op::Mul: { const Value &x = k(i.b), &y = k(i.c); if (x.isNumber() && y.isNumber()) setNumber(r[i.a], x.number() * y.number()); else r[i.a] = arithmetic(i.op, x, y); break; }
                case Op::Div: case Op::Mod: r[i.a] = arithmetic(i.op, k(i.b), k(i.c)); break;
                case Op::Eq:  r[i.a] = Value(k(i.b) == k(i.c)); break;
                case Op::Neq: r[i.a] = Value(!(k(i.b) == k(i.c))); break;
                case Op::Lt:  r[i.a] = Value(k(i.b).toNumber() < k(i.c).toNumber()); break;
                case Op::Le:  r[i.a] = Value(k(i.b).toNumber() <= k(i.c).toNumber()); break;
                case Op::Neg: { const Value& v = k(i.b); r[i.a] = v.kind() == ValueKind::Vec3 ? Value(-v.vec3()) : Value(-v.toNumber()); break; }
                case Op::Not:   r[i.a] = Value(!k(i.b).truthy()); break;
                case Op::Truth: r[i.a] = Value(k(i.b).truthy()); break;
                case Op::Jump:
                {
                    const Instr* to = code->code.data() + i.b;
                    if (to < at && ++steps > kMaxSteps) return failed(std::format("step limit ({}): this loop does not end", kMaxSteps));
                    at = to;
                    break;
                }
                case Op::JumpIf:    if (k(i.a).truthy()) at = code->code.data() + i.b; break;
                case Op::JumpIfNot: if (!k(i.a).truthy()) at = code->code.data() + i.b; break;
                case Op::Iterate:
                {
                    const Value& over = r[i.a];
                    const f64 n = r[i.a + 1].number();
                    const f64 size = over.kind() == ValueKind::List ? static_cast<f64>(over.items().size()) : over.toNumber();
                    if (n >= size) { at = code->code.data() + i.b; break; }
                    r[i.a + 2] = over.kind() == ValueKind::List ? Value(over.items()[static_cast<usize>(n)]) : Value(n);
                    setNumber(r[i.a + 1], n + 1.0);
                    break;
                }
                case Op::Call:
                {
                    if (f.frames.size() >= kMaxFrames || ++steps > kMaxSteps) return failed(std::format("call depth limit ({}) in '{}'", kMaxFrames, p.codes[i.b].name));
                    f.frames.back().at = static_cast<u32>(at - code->code.data());
                    enter(f, p.codes[i.b], f.frames.back().base + i.a, i.c);
                    enterFrame();
                    break;
                }
                case Op::Return:
                {
                    Value v = k(i.a);
                    const u32 base = f.frames.back().base;
                    f.frames.pop_back();
                    if (f.frames.empty())
                    {
                        scriptStats().instructions += count;
                        result = std::move(v);
                        return Outcome::Done;
                    }
                    f.registers[base] = std::move(v);
                    enterFrame();
                    break;
                }
                case Op::Native:
                {
                    const Native& n = natives()[i.b];
                    NativeCall c{ host, *this, m_self, { r + i.a + (n.entity ? 1 : 0), i.c }, {}, {} };
                    if (n.entity)
                    {
                        c.self = r[i.a].toEntity();
                        if (!scene.isValid(c.self)) return failed(std::format("there is no entity (nil) for {}()", n.name));
                    }
                    net::NetServices* const net = host.runtime ? host.runtime->net : nullptr;  // T25.8
                    const bool here = !net || net->called(i.b, m_self, c.self, c.args);
                    if (here) n.run(c);  // may run other scripts, never this fiber
                    else c.result = Value(true);
                    if (net) net->returned();
                    if (!c.error.empty()) return failed(c.error);
                    r[i.a] = std::move(c.result);
                    break;
                }
                case Op::Method:
                {
                    const std::string& name = p.names[i.b];
                    const EntityId e = r[i.a].toEntity();
                    if (!scene.isValid(e)) return failed(std::format("there is no entity (nil) for {}()", name));
                    ScriptInstance* other = host.runtime ? instanceOf(*host.runtime, e) : nullptr;
                    const auto fn = other ? other->m_program->functions.find(name) : p.functions.end();
                    if (!other || fn == other->m_program->functions.end())
                        return failed(std::format("{} has no function '{}'; a message is sent with 'send'", scene.name(e), name));
                    Value v;
                    if (!other->run(host, fn->second, { r + i.a + 1, i.c }, m_self, &v)) return failed(std::format("'{}' of {} failed", name, scene.name(e)));
                    if (other != this) host.runtime->wake(e, other->nextDue());
                    r[i.a] = std::move(v);
                    break;
                }
                case Op::Super:
                {
                    entity::EntityLogic* logic = code->layer < below.size() ? below[code->layer] : nullptr;
                    if (!logic || !host.runtime) break;
                    if (g_nested >= kMaxNested) return failed("call depth limit in super");
                    const std::string& event = p.names[i.b];
                    entity::EntityContext ctx = host.runtime->contextOf(m_self);
                    ++g_nested;
                    if (event == "start") logic->dispatchStart(ctx);
                    else if (event == "stop") logic->dispatchStop(ctx);
                    else if (event == "update") logic->dispatchUpdate(ctx, i.c ? static_cast<f32>(r[i.a].toNumber()) : 0.0f);
                    else
                    {
                        entity::Message m;
                        m.type = host.runtime->declareMessage(event);
                        m.from = f.sender;
                        m.to   = m_self;
                        for (u32 n = 0; n < i.c && n < m.values.size(); ++n) m.values[n] = toMessage(host, r[i.a + n]);
                        logic->dispatchMessage(ctx, m);
                    }
                    --g_nested;
                    break;
                }
                case Op::Spawn:
                {
                    std::unique_ptr<Fiber> n = takeFiber();
                    n->sender = f.sender;
                    n->due    = host.time;
                    n->stoppable = f.stoppable;
                    n->task      = f.task;
                    n->outlives  = i.c == 0;
                    const Code& body = p.codes[i.b];
                    if (n->registers.size() < static_cast<usize>(body.registers) + 1) n->registers.resize(static_cast<usize>(body.registers) + 1);
                    std::copy(r, r + i.a, n->registers.begin());
                    for (usize x = i.a; x < body.registers; ++x) n->registers[x] = Value{};
                    n->frames.push_back({ &body, 0, 0 });
                    Value none;
                    if (execute(host, *n, none) == Outcome::Waiting) keep(std::move(n));  // comes to its first wait at once
                    else giveBack(std::move(n));
                    break;
                }
                case Op::Wait:
                {
                    const f64 seconds = i.flag == 2 ? 0.0 : (std::max)(0.0, k(i.a).toNumber());
                    f.due       = (std::max)((i.flag == 1 ? f.due : host.time) + seconds, host.time);
                    f.nextFrame = i.flag == 2;
                    f.frames.back().at = static_cast<u32>(at - code->code.data());
                    scriptStats().instructions += count;
                    return Outcome::Waiting;
                }
                case Op::Send:
                {
                    if (!host.runtime) return failed("only the script of a class can send messages");
                    entity::Message m;
                    m.type = host.runtime->declareMessage(p.names[i.b]);
                    m.from = m_self;
                    m.to   = r[i.a].toEntity();
                    if (i.flag == 1 && !scene.isValid(m.to)) return failed(std::format("there is no entity (nil) to send '{}' to", p.names[i.b]));
                    for (u32 n = 0; n < i.c; ++n)
                    {
                        if (r[i.a + 1 + n].kind() == ValueKind::List) return failed("a list cannot be sent; send its elements");
                        m.values[n] = toMessage(host, r[i.a + 1 + n]);
                    }
                    host.runtime->send(std::move(m), static_cast<f32>(r[i.a + 1 + i.c].toNumber()));
                    break;
                }
                case Op::Node:
                    m_nodeTimes[i.a] = host.time;
                    if (scriptDebugger().active() && stopsAt(host, i.a, f.stoppable))
                    {
                        f.due = host.time + 1e-6;  // not in this frame any more
                        f.nextFrame = true;
                        f.frames.back().at = static_cast<u32>(at - code->code.data());
                        scriptStats().instructions += count;
                        return Outcome::Waiting;
                    }
                    break;
                case Op::Watch: m_watched[i.a] = { k(i.b), host.time }; break;
                case Op::Error: return failed(p.constants[i.a & 0x7FFF].string());
            }
        }
    }
}
