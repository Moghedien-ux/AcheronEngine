#include <Acheron/Game/Facts.h>
#include <format>

namespace acheron::game
{
    JsonValue factToJson(const FactValue& v) { return std::visit([](const auto& x) { return JsonValue(x); }, v); }
    FactValue factFromJson(const JsonValue& json)
    {
        if (json.isBool()) return json.asBool();
        if (json.isString()) return json.asString();
        return json.asNumber();
    }
    std::string factToString(const FactValue& v)
    {
        if (const bool* b = std::get_if<bool>(&v)) return *b ? "yes" : "no";
        if (const f64* n = std::get_if<f64>(&v)) return std::format("{:g}", *n);
        return std::get<std::string>(v);
    }

    const FactValue* Facts::find(std::string_view name) const
    {
        const auto it = m_facts.find(name);
        return it == m_facts.end() ? nullptr : &it->second.value;
    }

    f64 Facts::number(std::string_view name, f64 fallback) const
    {
        const FactValue* v = find(name);
        if (!v) return fallback;
        if (const f64* n = std::get_if<f64>(v)) return *n;
        if (const bool* b = std::get_if<bool>(v)) return *b ? 1.0 : 0.0;
        return fallback;
    }

    bool Facts::truthy(std::string_view name) const
    {
        const FactValue* v = find(name);
        if (!v) return false;
        if (const auto* s = std::get_if<std::string>(v)) return !s->empty();
        return number(name) != 0.0;
    }

    void Facts::set(std::string_view name, FactValue value)
    {
        if (name.empty()) return;
        const auto it = m_facts.find(name);
        if (it != m_facts.end())
        {
            if (it->second.value == value) return;
            it->second.value = value;
        }
        else m_facts.emplace(std::string(name), Fact{ value });
        note(name);
        if (changed) changed(std::string(name), value);
    }

    f64 Facts::add(std::string_view name, f64 by)
    {
        const f64 now = number(name) + by;
        set(name, now);
        return now;
    }

    void Facts::erase(std::string_view name)
    {
        const auto it = m_facts.find(name);
        if (it == m_facts.end()) return;
        if (it->second.declared) { set(name, FactValue(it->second.start)); return; }
        const std::string gone(name);  // `name` may be the one in the list
        m_facts.erase(it);
        note(gone);
        if (changed) changed(gone, FactValue(false));
    }

    void Facts::declare(const JsonValue& list)
    {
        std::erase_if(m_facts, [](const auto& f) { return f.second.declared && f.second.value == f.second.start; });
        for (auto& [name, f] : m_facts) { f.declared = false; f.note.clear(); f.start = false; }
        for (const JsonValue& j : list.asArray())
        {
            const std::string& name = j["name"].asString();
            if (name.empty()) continue;
            const FactValue start = factFromJson(j["value"]);
            const auto [it, isNew] = m_facts.try_emplace(name, Fact{ start });
            it->second.start    = start;
            it->second.note     = j["note"].asString();
            it->second.declared = true;
        }
        m_allChanged = ++m_revision;
    }

    JsonValue Facts::declared() const
    {
        JsonValue::Array out;
        for (const auto& [name, f] : m_facts)
        {
            if (!f.declared) continue;
            JsonValue::Object o;
            o["name"]  = name;
            o["value"] = factToJson(f.start);
            if (!f.note.empty()) o["note"] = f.note;
            out.emplace_back(std::move(o));
        }
        return JsonValue(std::move(out));
    }

    void Facts::restart()
    {
        std::erase_if(m_facts, [](const auto& f) { return !f.second.declared; });
        for (auto& [name, f] : m_facts) f.value = f.start;
        m_allChanged = ++m_revision;
    }

    JsonValue Facts::save() const
    {
        JsonValue::Object out;
        for (const auto& [name, f] : m_facts)
            if (!name.starts_with("temp.") && (!f.declared || f.value != f.start)) out[name] = factToJson(f.value);
        return JsonValue(std::move(out));
    }

    void Facts::load(const JsonValue& saved)
    {
        restart();
        for (const auto& [name, v] : saved.asObject()) m_facts[name].value = factFromJson(v);
        m_allChanged = ++m_revision;
    }

    bool factMatches(std::string_view pattern, std::string_view name) noexcept
    {
        if (pattern.ends_with('*')) return name.starts_with(pattern.substr(0, pattern.size() - 1));
        return pattern == name;
    }
}
