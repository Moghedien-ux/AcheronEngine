// Scripts in saved games (T21.7). Variables go by name and survive a new version of the script. Handlers in the middle of a
// wait are saved with their registers and go on where they were; that needs exactly the same code, so the program has a hash.
#include "ScriptNatives.h"
#include "ScriptVm.h"
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/World/Scene.h>
#include <atomic>

namespace acheron::script
{
    namespace
    {
        u64 mix(u64 h, const void* data, usize size)
        {
            const u8* p = static_cast<const u8*>(data);
            for (usize i = 0; i < size; ++i) h = (h ^ p[i]) * 1099511628211ull;
            return h;
        }
        u64 mix(u64 h, std::string_view s) { return mix(mix(h, s.data(), s.size()), "", 1); }

        // Two variables can be the same list; they still are after loading.
        struct Lists { std::vector<const void*> known; };
        struct LoadedLists { std::vector<Value> known; };

        JsonValue toJson(const ScriptHost& host, const Value& v, Lists& lists)
        {
            JsonValue::Object o;
            switch (v.kind())
            {
                case ValueKind::Nil:    return JsonValue();
                case ValueKind::Bool:   return JsonValue(v.boolean());
                case ValueKind::Number:
                    if (std::isfinite(v.number())) return JsonValue(v.number());
                    o["number"] = std::isnan(v.number()) ? "nan" : (v.number() > 0.0 ? "inf" : "-inf");
                    break;
                case ValueKind::String: return JsonValue(v.string());
                case ValueKind::Vec3:   { const Vec3 x = v.vec3(); o["vec"] = JsonValue(JsonValue::Array{ JsonValue(x.x), JsonValue(x.y), JsonValue(x.z) }); break; }
                case ValueKind::Entity: o["entity"] = host.scene->isValid(v.toEntity()) ? reflect::uuidText(host.scene->uuid(v.toEntity())) : std::string(); break;
                case ValueKind::Asset:  o["asset"] = v.assetId() ? host.assets->pathOf(v.assetId()) : std::string(); break;
                case ValueKind::List:
                {
                    const void* identity = &v.items();
                    const auto it = std::find(lists.known.begin(), lists.known.end(), identity);
                    o["list"] = static_cast<u32>(it - lists.known.begin());
                    if (it != lists.known.end()) break;
                    lists.known.push_back(identity);
                    JsonValue::Array items;
                    for (const Value& x : v.items()) items.push_back(toJson(host, x, lists));
                    o["items"] = JsonValue(std::move(items));
                    break;
                }
            }
            return JsonValue(std::move(o));
        }

        Value fromJson(const ScriptHost& host, const JsonValue& j, LoadedLists& lists)
        {
            if (j.isBool()) return Value(j.asBool());
            if (j.isNumber()) return Value(j.asNumber());
            if (j.isString()) return Value(j.asString());
            if (const JsonValue& x = j["vec"]; x.isArray()) return Value(Vec3{ x[0].asFloat(), x[1].asFloat(), x[2].asFloat() });
            if (j.contains("entity")) { const u64 id = reflect::uuidOf(j["entity"].asString()); return Value(id ? host.scene->findByUuid(id) : ecs::kNullEntity); }
            if (j.contains("asset")) return Value::asset(j["asset"].asString().empty() ? 0 : content::AssetDatabase::idFromPath(j["asset"].asString()));
            if (j.contains("number"))
            {
                const std::string& s = j["number"].asString();
                return Value(s == "nan" ? std::numeric_limits<f64>::quiet_NaN() : (s == "inf" ? std::numeric_limits<f64>::infinity() : -std::numeric_limits<f64>::infinity()));
            }
            if (j.contains("list"))
            {
                const usize n = j["list"].asUint();
                if (n < lists.known.size()) return lists.known[n];
                const Value list = Value::list({});
                lists.known.push_back(list);
                for (const JsonValue& x : j["items"].asArray()) { Value v = fromJson(host, x, lists); list.items().push_back(std::move(v)); }
                return list;
            }
            return {};
        }
    }

    u64 programHash(const Program& p)
    {
        std::atomic_ref<u64> known(p.hash);  // saving asks from several threads; they all find the same
        if (const u64 h = known.load(); h != 0) return h;
        u64 h = 14695981039346656037ull;
        for (const Code& c : p.codes)
        {
            h = mix(h, c.name);
            h = mix(h, &c.registers, sizeof(c.registers));
            for (const Instr& i : c.code)
            {
                // A native goes by its name: the numbers change when the engine gets new ones. Field by field, not the gaps between them.
                const u64 parts[] = { static_cast<u64>(i.op), static_cast<u64>(i.flag), static_cast<u64>(i.a), i.op == Op::Native ? 0 : static_cast<u64>(i.b), static_cast<u64>(i.c) };
                h = mix(h, parts, sizeof(parts));
                if (i.op == Op::Native) h = mix(h, natives()[i.b].name);
            }
        }
        for (const Value& v : p.constants) h = mix(mix(h, kindName(v.kind())), v.toString());
        for (const FieldRef& f : p.fields)
        {
            h = mix(mix(h, f.type ? f.type->name : std::string()), f.field.name);
            h = mix(h, &f.field.type, sizeof(f.field.type));
        }
        for (const auto* names : { &p.names, &p.variables, &p.parts }) for (const std::string& s : *names) h = mix(h, s);
        h = h ? h : 1;
        known.store(h);
        return h;
    }

    void ScriptInstance::save(const ScriptHost& host, JsonValue::Object& out) const
    {
        Lists lists;
        JsonValue::Object variables;
        // By name, as load() meets them: a list is written out where it comes first.
        std::map<std::string_view, usize> byName;
        for (usize i = 0; i < m_variables.size(); ++i) byName[m_program->variables[i]] = i;
        for (const auto& [name, i] : byName) variables[std::string(name)] = toJson(host, m_variables[i], lists);
        if (!variables.empty()) out["variables"] = JsonValue(std::move(variables));
        out["random"] = random;
        if (std::all_of(m_waiting.begin(), m_waiting.end(), [](const auto& f) { return f->task != 0 && !f->outlives; })) return;  // T24.2: tasks are decided on anew
        out["code"] = reflect::uuidText(programHash(*m_program));
        JsonValue::Array waiting;
        for (const std::unique_ptr<Fiber>& f : m_waiting)
        {
            if (f->task != 0 && !f->outlives) continue;
            JsonValue::Object o;
            o["due"]    = f->due;
            o["sender"] = host.scene->isValid(f->sender) ? reflect::uuidText(host.scene->uuid(f->sender)) : std::string();
            if (f->nextFrame) o["nextFrame"] = true;
            JsonValue::Array frames, registers;
            usize used = 0;
            for (const Fiber::Frame& frame : f->frames)
            {
                frames.emplace_back(JsonValue::Array{ JsonValue(static_cast<u32>(frame.code - m_program->codes.data())), JsonValue(frame.at), JsonValue(frame.base) });
                used = (std::max)(used, static_cast<usize>(frame.base) + frame.code->registers);
            }
            for (usize i = 0; i < used; ++i) registers.push_back(toJson(host, f->registers[i], lists));
            o["frames"]    = JsonValue(std::move(frames));
            o["registers"] = JsonValue(std::move(registers));
            waiting.emplace_back(std::move(o));
        }
        out["waiting"] = JsonValue(std::move(waiting));
    }

    void ScriptInstance::load(const ScriptHost& host, const JsonValue& saved)
    {
        LoadedLists lists;
        // In the order they were written, also those that are gone: the lists are numbered by it.
        for (const auto& [name, json] : saved["variables"].asObject())
        {
            Value v = fromJson(host, json, lists);
            if (Value* mine = variable(name)) *mine = std::move(v);
        }
        random = saved["random"].asUint(random);
        dropWaiting();
        const JsonValue::Array& waiting = saved["waiting"].asArray();
        if (waiting.empty()) return;
        if (saved["code"].asString() != reflect::uuidText(programHash(*m_program))) { m_lost = true; return; }
        for (const JsonValue& j : waiting)
        {
            auto f = std::make_unique<Fiber>();
            f->due       = j["due"].asNumber();
            f->nextFrame = j["nextFrame"].asBool();
            if (const u64 id = reflect::uuidOf(j["sender"].asString())) f->sender = host.scene->findByUuid(id);
            for (const JsonValue& r : j["registers"].asArray()) f->registers.push_back(fromJson(host, r, lists));
            bool fits = !j["frames"].asArray().empty();
            for (const JsonValue& frame : j["frames"].asArray())
            {
                const u32 code = frame[0].asUint(~0u), at = frame[1].asUint(), base = frame[2].asUint();
                fits = fits && code < m_program->codes.size() && at < m_program->codes[code].code.size() && static_cast<usize>(base) + m_program->codes[code].registers <= f->registers.size();
                if (fits) f->frames.push_back({ &m_program->codes[code], at, base });
            }
            if (fits) keep(std::move(f));
            else m_lost = true;  // the file was changed by hand
        }
    }
}
