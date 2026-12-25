#include <Acheron/Physics/PhysicsRules.h>
#include <algorithm>

namespace acheron::physics
{
    namespace
    {
        PhysicsRules& current() { static PhysicsRules r; return r; }
        u64 g_revision = 1;
    }

    const PhysicsRules& rules() noexcept { return current(); }
    void setRules(const PhysicsRules& r) { if (current() == r) return; current() = r; ++g_revision; }
    u64 rulesRevision() noexcept { return g_revision; }

    PhysicsRules::PhysicsRules()
    {
        meets.fill(0xFFFF);
        setMeets(4, 4, false);
        materials = {
            { "Wood",   0.50f, 0.25f,  650.0f }, { "Metal",  0.35f, 0.15f, 7800.0f }, { "Stone", 0.65f, 0.10f, 2500.0f }, { "Glass", 0.30f, 0.20f, 2500.0f },
            { "Rubber", 1.00f, 0.75f, 1100.0f }, { "Ice",    0.05f, 0.05f,  900.0f }, { "Flesh", 0.70f, 0.05f, 1000.0f }, { "Foam",  0.60f, 0.30f,   50.0f } };
    }

    void PhysicsRules::setMeets(u32 a, u32 b, bool meet) noexcept
    {
        if (a >= kLayers || b >= kLayers) return;
        const auto put = [&](u32 x, u32 y) { meets[x] = static_cast<u16>(meet ? meets[x] | (1u << y) : meets[x] & ~(1u << y)); };
        put(a, b);
        put(b, a);
    }

    const PhysicsMaterial* PhysicsRules::find(std::string_view material) const noexcept
    {
        if (material.empty()) return nullptr;
        const auto it = std::find_if(materials.begin(), materials.end(), [&](const PhysicsMaterial& m) { return m.name == material; });
        return it != materials.end() ? &*it : nullptr;
    }

    u32 PhysicsRules::layer(std::string_view name) const noexcept
    {
        for (u32 i = 0; i < kLayers; ++i) if (!name.empty() && layers[i] == name) return i;
        return kLayers;
    }

    JsonValue PhysicsRules::toJson() const
    {
        JsonValue::Array names, apart, stuff;
        for (const std::string& s : layers) names.emplace_back(s);
        for (u32 a = 0; a < kLayers; ++a)
            for (u32 b = a; b < kLayers; ++b)
                if (!((meets[a] >> b) & 1u)) { JsonValue::Array p; p.emplace_back(a); p.emplace_back(b); apart.emplace_back(std::move(p)); }
        for (const PhysicsMaterial& m : materials)
        {
            JsonValue::Object o;
            o["name"] = m.name;
            o["friction"] = m.friction;
            o["restitution"] = m.restitution;
            o["density"] = m.density;
            stuff.emplace_back(std::move(o));
        }
        JsonValue::Object o;
        o["layers"]    = JsonValue(std::move(names));
        o["apart"]     = JsonValue(std::move(apart));
        o["materials"] = JsonValue(std::move(stuff));
        return JsonValue(std::move(o));
    }

    void PhysicsRules::fromJson(const JsonValue& json)
    {
        if (json["layers"].isArray())
        {
            const auto& l = json["layers"].asArray();
            for (u32 i = 0; i < kLayers; ++i) layers[i] = i < l.size() ? l[i].asString() : std::string();
            if (layers[0].empty()) layers[0] = "Default";
        }
        if (json["apart"].isArray())
        {
            meets.fill(0xFFFF);
            for (const JsonValue& p : json["apart"].asArray())
                if (p.isArray() && p.asArray().size() == 2) setMeets(p.asArray()[0].asUint(kLayers), p.asArray()[1].asUint(kLayers), false);
        }
        if (json["materials"].isArray())
        {
            materials.clear();
            for (const JsonValue& m : json["materials"].asArray())
            {
                PhysicsMaterial k;
                k.name = m["name"].asString();
                if (k.name.empty() || find(k.name)) continue;
                k.friction    = std::clamp(static_cast<f32>(m["friction"].asNumber(k.friction)), 0.0f, 4.0f);
                k.restitution = std::clamp(static_cast<f32>(m["restitution"].asNumber(k.restitution)), 0.0f, 1.0f);
                k.density     = std::clamp(static_cast<f32>(m["density"].asNumber(k.density)), 1.0f, 30000.0f);
                materials.push_back(std::move(k));
            }
        }
    }
}
