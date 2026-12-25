#include <Acheron/VFX/Effect.h>
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Core/JsonWriter.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/World/Scene.h>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>

namespace acheron::vfx
{
    using namespace world;
    using ecs::EntityId;

    namespace
    {
        Value fixed(Vec4 v) { Value x; x.a = v; return x; }
        Value number(f32 v) { return fixed({ v, v, v, v }); }
        Value between(Vec4 a, Vec4 b) { Value x; x.kind = ValueKind::Random; x.a = a; x.b = b; return x; }
        Value between(f32 a, f32 b) { return between(Vec4{ a, a, a, a }, Vec4{ b, b, b, b }); }
        Value curve(std::vector<Key> keys) { Value x; x.kind = ValueKind::Curve; x.keys = std::move(keys); if (!x.keys.empty()) x.a = x.keys.front().value; return x; }
        Value choice(const char* what) { Value x; x.text = what; return x; }
        Vec4 one(f32 v) { return { v, v, v, v }; }
        Vec4 lerp4(const Vec4& a, const Vec4& b, f32 t) { return { a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t }; }
        Vec4 times(const Vec4& a, const Vec4& b) { return { a.x * b.x, a.y * b.y, a.z * b.z, a.w * b.w }; }
        bool hasNumbers(FieldType t) { return t == FieldType::Number || t == FieldType::Vector || t == FieldType::Color; }
        u32 partsOf(FieldType t) { return t == FieldType::Number ? 1 : 3; }

        i32 choiceIndex(const FieldInfo& f, const std::string& text)
        {
            i32 i = 0;
            for (usize from = 0; from <= f.choices.size(); ++i)
            {
                const usize to = (std::min)(f.choices.find('|', from), f.choices.size());
                if (f.choices.substr(from, to - from) == text) return i;
                from = to + 1;
            }
            return 0;
        }

        std::vector<BlockInfo> makeInfos()
        {
            using enum FieldType;
            using enum Stage;
            const FieldInfo glow{ "blend", "Blend", Choice, choice("Glow"), 0, 0, 0, "Glow adds its light. Smoke covers what is behind.", "Glow|Smoke" };
            const FieldInfo lit{ "lit", "Lit by the Scene", Flag, number(1), 0, 0, 0, "Only with Smoke: sun, shadows, lamps and ambient light." };
            std::vector<BlockInfo> v;
            // ---- Spawn: on the CPU ----
            v.push_back({ "rate", "Rate", Spawn, { { "perSecond", "Per Second", Number, number(30), 0, 100000, 0.5f } }, "", "Particles all the time." });
            v.push_back({ "burst", "Burst", Spawn, { { "count", "Count", Number, number(20), 0, 65536, 0.5f }, { "at", "At (s)", Number, number(0), 0, 1000, 0.01f }, { "every", "Again Every (s)", Number, number(0), 0, 1000, 0.01f, "0: once in each round" } }, "", "Many at once." });
            v.push_back({ "distance", "By Distance", Spawn, { { "perMetre", "Per Metre", Number, number(5), 0, 10000, 0.1f } }, "", "While the entity moves." });
            // ---- Start ----
            v.push_back({ "life", "Life", Start, { { "seconds", "Seconds", Number, between(1, 2), 0.02f, 600, 0.01f } }, "p.maxLife = max($seconds, 0.02);" });
            v.push_back({ "size", "Size", Start, { { "metres", "Radius (m)", Number, number(0.1f), 0, 1000, 0.005f } }, "p.size0 = $metres;" });
            v.push_back({ "sphere", "In a Sphere", Start, { { "radius", "Radius (m)", Number, number(0.3f), 0, 1000, 0.01f }, { "shell", "Only its Surface", Flag, number(0) } },
                "{ const float3 d = FxDirection(p.seed, 901u); at += d * $radius * ($shell ? 1.0 : pow(FxRandom(p.seed, 902u), 0.3333)); }" });
            v.push_back({ "box", "In a Box", Start, { { "size", "Size (m)", Vector, fixed({ 1, 1, 1, 0 }), 0, 10000, 0.01f } }, "at += (FxRandom3(p.seed, 911u) - 0.5) * $size;" });
            v.push_back({ "disc", "On a Disc", Start, { { "radius", "Radius (m)", Number, number(0.5f), 0, 10000, 0.01f }, { "inner", "Hole", Number, number(0), 0, 1, 0.005f, "0 a disc, 1 only the ring" } },
                "{ const float a = FxRandom(p.seed, 921u) * 6.2831853, q = $inner; at += float3(cos(a), 0, sin(a)) * $radius * sqrt(lerp(q * q, 1.0, FxRandom(p.seed, 922u))); }" });
            v.push_back({ "line", "On a Line", Start, { { "to", "To (m)", Vector, fixed({ 0, 1, 0, 0 }), -10000, 10000, 0.01f } }, "at += $to * FxRandom(p.seed, 931u);" });
            v.push_back({ "offset", "Offset", Start, { { "by", "By (m)", Vector, fixed({ 0, 0, 0, 0 }), -10000, 10000, 0.01f } }, "at += $by;" });
            v.push_back({ "cone", "Speed in a Cone", Start, { { "speed", "Speed (m/s)", Number, between(1, 3), -1000, 1000, 0.02f }, { "angle", "Opening (deg)", Number, number(25), 0, 180, 0.5f }, { "towards", "Towards", Vector, fixed({ 0, 1, 0, 0 }), -1, 1, 0.01f } },
                "speed += FxCone(p.seed, 941u, $towards, radians($angle)) * $speed;" });
            v.push_back({ "outward", "Speed Outward", Start, { { "speed", "Speed (m/s)", Number, number(2), -1000, 1000, 0.02f } }, "speed += (dot(at, at) > 1e-10 ? normalize(at) : FxDirection(p.seed, 951u)) * $speed;", "Away from the middle, where the shape put it." });
            v.push_back({ "push", "Speed", Start, { { "speed", "Speed (m/s)", Vector, between({ -1, 0, -1, 0 }, { 1, 1, 1, 0 }), -1000, 1000, 0.02f } }, "speed += $speed;" });
            v.push_back({ "inherit", "Speed of the Entity", Start, { { "share", "Share", Number, number(0.5f), -10, 10, 0.01f } }, "world += fx.speed * $share;" });
            // ---- Move ----
            v.push_back({ "gravity", "Gravity", Move, { { "pull", "Pull (m/s2)", Vector, fixed({ 0, -9.81f, 0, 0 }), -1000, 1000, 0.05f } }, "force += $pull;" });
            v.push_back({ "force", "Force", Move, { { "push", "Push (m/s2)", Vector, fixed({ 0, 1, 0, 0 }), -1000, 1000, 0.05f } }, "force += FxTurn(fx, $push);", "Turns with the entity." });
            v.push_back({ "drag", "Drag", Move, { { "amount", "Per Second", Number, number(1), 0, 100, 0.01f } }, "drag += $amount;" });
            v.push_back({ "noise", "Turbulence", Move, { { "strength", "Strength (m/s2)", Number, number(2), -1000, 1000, 0.05f }, { "detail", "Detail", Number, number(1), 0.01f, 20, 0.01f, "Higher: smaller swirls" }, { "change", "Change", Number, number(1), 0, 20, 0.01f } },
                "force += FxNoise(p.position, $detail, fx.time * $change) * $strength;" });
            v.push_back({ "vortex", "Vortex", Move, { { "swirl", "Swirl (m/s2)", Number, number(6), -1000, 1000, 0.05f }, { "pull", "Pull In (m/s2)", Number, number(2), -1000, 1000, 0.05f }, { "radius", "Radius (m)", Number, number(2), 0.01f, 1000, 0.02f }, { "axis", "Axis", Vector, fixed({ 0, 1, 0, 0 }), -1, 1, 0.01f } },
                "force += FxVortex(p.position - fx.at, FxTurn(fx, $axis), $swirl, $pull, $radius);" });
            v.push_back({ "attract", "Pull to a Point", Move, { { "to", "Point (m)", Vector, fixed({ 0, 1, 0, 0 }), -10000, 10000, 0.01f, "Seen from the entity" }, { "strength", "Pull (m/s2)", Number, number(10), -10000, 10000, 0.05f }, { "ends", "Ends There (m)", Number, number(0), 0, 1000, 0.01f, "It is gone when it is this near. 0: never" } },
                "{ const float3 d = fx.at + FxTurn(fx, $to) * fx.scale - p.position; const float l = length(d); force += d / max(l, 0.05) * $strength; if (l < $ends) p.age = p.maxLife; }" });
            v.push_back({ "wind", "Wind", Move, { { "catches", "Catches", Number, number(1), 0, 50, 0.01f, "How fast it takes the speed of the air there: wind with gusts, force zones, blasts" } }, "force += (AirForEffects(p.position) - p.velocity) * $catches;" });
            v.push_back({ "limit", "Top Speed", Move, { { "most", "Most (m/s)", Number, number(10), 0, 1000, 0.05f } }, "{ const float s = length(p.velocity), m = $most; if (s > m) p.velocity *= m / s; }" });
            v.push_back({ "follow", "Stays With the Entity", Move, { { "share", "Share", Number, number(1), 0, 1, 0.01f } }, "p.position += fx.moved * $share;" });
            v.push_back({ "floor", "Ends Below", Move, { { "height", "Height (m)", Number, number(0), -1000, 1000, 0.01f, "Seen from the entity" } }, "if (p.position.y < fx.at.y + $height * fx.scale) p.age = p.maxLife;" });
            v.push_back({ "collide", "Collides", Move, { { "bounce", "Bounce", Number, number(0.5f), 0, 1, 0.01f }, { "friction", "Friction", Number, number(0.2f), 0, 1, 0.01f }, { "ends", "Ends There", Number, number(0), 0, 1, 0.01f, "The share that is gone after a hit" }, { "thickness", "Thickness (m)", Number, number(0.35f), 0.05f, 10, 0.01f } }, "", "With what the camera sees.", "collide" });
            v.push_back({ "movecode", "Own Code", Move, { { "code", "HLSL", Text, choice("force += float3(0, sin(t * 20.0) * 5.0, 0);") } }, "$code", "p.position, p.velocity, p.age, p.maxLife; force, drag; t = 0..1 of its life, dt; fx.at, fx.time; FxRandom(p.seed, 1u)" });
            // ---- Look ----
            v.push_back({ "sprite", "Sprite", Look, { glow, lit, { "texture", "Texture", Texture }, { "columns", "Columns", Number, number(1), 1, 16, 0.05f }, { "rows", "Rows", Number, number(1), 1, 16, 0.05f, "8 x 8 without a texture: the smoke of the engine" }, { "frames", "Pictures per Second", Number, number(0), 0, 240, 0.1f, "0: once through its life" } }, "", "A soft round spot, a puff of smoke or a picture that looks at the camera.", "draw" });
            v.push_back({ "trail", "Trail", Look, { glow, lit, { "seconds", "Length (s)", Number, number(0.4f), 0.02f, 10, 0.01f } }, "", "A band along the way of each particle.", "draw" });
            v.push_back({ "strip", "Strip Behind the Entity", Look, { glow, lit, { "blade", "Blade (m)", Number, number(0), 0, 100, 0.01f, "Along the entity's up. 0: a band that looks at the camera" }, { "seconds", "Length (s)", Number, number(0.3f), 0.05f, 20, 0.01f } }, "", "One band behind the entity, as of a sword. Uses Colour, Brightness and Size of this layer.", "draw" });
            v.push_back({ "mesh", "Mesh", Look, { { "blend", "Blend", Choice, choice("Solid"), 0, 0, 0, "", "Solid|Glow" }, { "mesh", "Mesh", Mesh }, { "material", "Material", Material }, { "spin", "Spin (rad/s)", Number, number(3), 0, 100, 0.05f } }, "", "", "draw" });
            v.push_back({ "colour", "Colour", Look, { { "is", "Colour", Color, fixed({ 1, 1, 1, 1 }) } }, "look.color *= $is;" });
            v.push_back({ "brightness", "Brightness", Look, { { "is", "Times", Number, number(5), 0, 10000, 0.05f } }, "look.color *= $is;" });
            v.push_back({ "opacity", "Opacity", Look, { { "is", "Opacity", Number, curve({ { 0, one(0) }, { 0.15f, one(1) }, { 0.7f, one(1) }, { 1, one(0) } }), 0, 1, 0.01f } }, "look.alpha *= saturate($is);" });
            v.push_back({ "grow", "Size Over Life", Look, { { "times", "Times", Number, curve({ { 0, one(0.3f) }, { 1, one(1) } }), 0, 1000, 0.01f } }, "look.size *= $times;" });
            v.push_back({ "turn", "Rotation", Look, { { "start", "At the Start (deg)", Number, between(0, 360), -3600, 3600, 1 }, { "speed", "Per Second (deg)", Number, between(-30, 30), -36000, 36000, 1 } }, "look.angle += radians($start + $speed * p.age);" });
            v.push_back({ "stretch", "Stretched by Speed", Look, { { "seconds", "Seconds", Number, number(0.04f), 0, 10, 0.001f, "As long as its way in this time" } }, "look.stretch += $seconds;" });
            v.push_back({ "bySpeed", "Size by Speed", Look, { { "slow", "When Slow", Number, number(0.5f), 0, 100, 0.01f }, { "fast", "When Fast", Number, number(1), 0, 100, 0.01f }, { "at", "Fast Is (m/s)", Number, number(5), 0.01f, 1000, 0.05f } }, "look.size *= lerp($slow, $fast, saturate(length(p.velocity) / $at));" });
            v.push_back({ "flicker", "Flicker", Look, { { "amount", "Amount", Number, number(0.5f), 0, 1, 0.01f }, { "speed", "Per Second", Number, number(12), 0, 240, 0.1f } }, "look.color *= 1.0 - $amount * FxRandom(p.seed, 961u + uint(p.age * $speed));" });
            v.push_back({ "light", "Lights the Scene", Look, { { "range", "Range (m)", Number, number(5), 0.1f, 200, 0.05f }, { "strength", "Strength", Number, number(2), 0, 1000, 0.02f } }, "", "The brightest particles light what is around them.", "light" });
            v.push_back({ "fog", "In the Fog", Look, { { "density", "Density", Number, number(1), 0, 4, 0.01f } }, "", "Smoke becomes part of the volumetric fog, fire lights it.", "fog" });
            v.push_back({ "lookcode", "Own Code", Look, { { "code", "HLSL", Text, choice("look.color.r *= 1.0 + t;") } }, "$code", "look.color, .alpha, .size, .angle, .stretch; t = 0..1 of its life; p, fx" });
            // ---- Events ----
            const FieldInfo to{ "layer", "Layer", FieldType::Layer }, count{ "count", "Particles", Number, number(4), 1, 16, 0.05f }, inherits{ "inherit", "Share of Speed", Number, number(0.3f), 0, 2, 0.01f };
            v.push_back({ "atEnd", "When It Ends", Event, { to, count, inherits }, "", "Particles of another layer appear where this one ends.", "event" });
            v.push_back({ "atHit", "When It Hits", Event, { to, count, inherits }, "", "Needs Collides.", "event" });
            v.push_back({ "always", "On Its Way", Event, { to, count, inherits, { "every", "Every (s)", Number, number(0.1f), 0.02f, 100, 0.01f } }, "", "", "event" });
            return v;
        }

        // ---- reading and writing --------------------------------------------------------------------------------------------
        JsonValue numbers(const Vec4& v, u32 parts)
        {
            if (parts == 1) return JsonValue(v.x);
            return JsonValue(JsonValue::Array{ JsonValue(v.x), JsonValue(v.y), JsonValue(v.z) });
        }
        Vec4 numbersOf(const JsonValue& j, const Vec4& otherwise)
        {
            if (j.isNumber()) return one(j.asFloat());
            if (!j.isArray() || j.size() == 0) return otherwise;
            Vec4 v = otherwise;
            f32* to[4] = { &v.x, &v.y, &v.z, &v.w };
            for (usize i = 0; i < j.size() && i < 4; ++i) *to[i] = j[i].asFloat();
            return v;
        }

        JsonValue write(const Value& v, const FieldInfo& f)
        {
            if (f.type == FieldType::Flag) return JsonValue(v.a.x != 0.0f);
            if (!hasNumbers(f.type)) return JsonValue(v.text);
            const u32 parts = partsOf(f.type);
            JsonValue::Object o;
            switch (v.kind)
            {
                case ValueKind::Fixed: return numbers(v.a, parts);
                case ValueKind::Random: o["random"] = JsonValue(JsonValue::Array{ numbers(v.a, parts), numbers(v.b, parts) }); break;
                case ValueKind::Parameter: o["parameter"] = JsonValue(v.text); o["times"] = numbers(v.a, parts); break;
                case ValueKind::Curve:
                {
                    JsonValue::Array keys;
                    for (const Key& k : v.keys) keys.push_back(JsonValue(JsonValue::Array{ JsonValue(k.at), numbers(k.value, parts) }));
                    o["curve"] = JsonValue(std::move(keys));
                    break;
                }
            }
            return JsonValue(std::move(o));
        }

        Value read(const JsonValue& j, const FieldInfo& f)
        {
            Value v = f.initial;
            if (j.isNull()) return v;
            if (f.type == FieldType::Flag) { v.a = one(j.isBool() ? (j.asBool() ? 1.0f : 0.0f) : j.asFloat()); return v; }
            if (!hasNumbers(f.type)) { v.text = j.asString(); return v; }
            if (!j.isObject()) { v = fixed(numbersOf(j, f.initial.a)); return v; }
            v = {};
            if (j.contains("random")) { v.kind = ValueKind::Random; v.a = numbersOf(j["random"][0], {}); v.b = numbersOf(j["random"][1], v.a); }
            else if (j.contains("parameter")) { v.kind = ValueKind::Parameter; v.text = j["parameter"].asString(); v.a = numbersOf(j["times"], one(1)); }
            else if (j.contains("curve"))
            {
                v.kind = ValueKind::Curve;
                for (const JsonValue& k : j["curve"].asArray()) v.keys.push_back({ std::clamp(k[0].asFloat(), 0.0f, 1.0f), numbersOf(k[1], {}) });
                std::stable_sort(v.keys.begin(), v.keys.end(), [](const Key& a, const Key& b) { return a.at < b.at; });
                if (!v.keys.empty()) v.a = v.keys.front().value;
            }
            return v;
        }

        const char* typeName(FieldType t) { return t == FieldType::Vector ? "vector" : t == FieldType::Color ? "color" : "number"; }

        u64 hashOf(std::string_view s)
        {
            u64 h = 1469598103934665603ull;
            for (const char c : s) { h ^= static_cast<u8>(c); h *= 1099511628211ull; }
            return h;
        }

        bool counts(const Layer& layer, const Block& b) { return b.on && (b.info->group.empty() || std::ranges::none_of(layer.blocks.begin() + (&b - layer.blocks.data()) + 1, layer.blocks.end(), [&](const Block& o) { return o.on && o.info->group == b.info->group; })); }

        f32 random(u32& seed)
        {
            seed = seed * 747796405u + 2891336453u;
            const u32 w = ((seed >> ((seed >> 28u) + 4u)) ^ seed) * 277803737u;
            return static_cast<f32>(((w >> 22u) ^ w) & 0xFFFFFFu) / 16777215.0f;
        }
        f32 now(const Value& v, const ParameterOf& parameter, f32 time, u32& seed)
        {
            switch (v.kind)
            {
                case ValueKind::Random: return v.a.x + (v.b.x - v.a.x) * random(seed);
                case ValueKind::Curve: return v.at(time).x;
                case ValueKind::Parameter: return parameter(v.text).x * v.a.x;
                default: return v.a.x;
            }
        }
        // For what the particle system takes as one number.
        Vec4 steady(const Value& v, f32 t = 0.0f) { return v.kind == ValueKind::Curve ? v.at(t) : v.kind == ValueKind::Random ? lerp4(v.a, v.b, 0.5f) : v.a; }
    }

    Vec4 Value::at(f32 t) const
    {
        if (keys.empty()) return a;
        if (t <= keys.front().at) return keys.front().value;
        for (usize i = 1; i < keys.size(); ++i)
            if (t <= keys[i].at) return lerp4(keys[i - 1].value, keys[i].value, (t - keys[i - 1].at) / (std::max)(keys[i].at - keys[i - 1].at, 1e-6f));
        return keys.back().value;
    }

    std::span<const BlockInfo> blockInfos()
    {
        static const std::vector<BlockInfo> kInfos = makeInfos();
        return kInfos;
    }
    const BlockInfo* blockInfo(std::string_view name)
    {
        for (const BlockInfo& b : blockInfos()) if (b.name == name) return &b;
        return nullptr;
    }

    const Value& Block::operator[](std::string_view field) const
    {
        static const Value kNone;
        for (usize i = 0; info && i < info->fields.size() && i < values.size(); ++i) if (info->fields[i].name == field) return values[i];
        return kNone;
    }
    Block makeBlock(std::string_view name)
    {
        Block b;
        b.info = blockInfo(name);
        if (b.info) for (const FieldInfo& f : b.info->fields) b.values.push_back(f.initial);
        return b;
    }
    const Block* Layer::find(std::string_view block) const
    {
        const Block* out = nullptr;
        for (const Block& b : blocks) if (b.info->name == block && counts(*this, b)) out = &b;
        return out;
    }
    const Parameter* Effect::parameter(std::string_view name) const
    {
        for (const Parameter& p : parameters) if (p.name == name) return &p;
        return nullptr;
    }

    std::optional<Effect> readEffect(const std::string& text, std::string& error)
    {
        error.clear();
        const auto json = JsonValue::parse(text);
        if (!json) { error = json.error(); return std::nullopt; }
        if ((*json)["format"].asString() != "AcheronEffect") { error = "this is not an effect"; return std::nullopt; }
        Effect e;
        e.duration = std::clamp((*json)["duration"].asFloat(2.0f), 0.01f, 3600.0f);
        e.loops    = (*json)["loops"].asBool(true);
        e.prewarm  = std::clamp((*json)["prewarm"].asFloat(), 0.0f, 60.0f);
        e.range    = (std::max)((*json)["range"].asFloat(), 0.0f);
        if (const JsonValue& v = (*json)["vibration"]; v.isObject())
        {
            e.feltLow     = std::clamp(v["low"].asFloat(), 0.0f, 1.0f);
            e.feltHigh    = std::clamp(v["high"].asFloat(), 0.0f, 1.0f);
            e.feltSeconds = std::clamp(v["seconds"].asFloat(e.feltSeconds), 0.01f, 60.0f);
            e.feltRadius  = (std::max)(v["radius"].asFloat(e.feltRadius), 0.0f);
        }
        for (const JsonValue& p : (*json)["parameters"].asArray())
        {
            const std::string& type = p["type"].asString();
            e.parameters.push_back({ p["name"].asString(), type == "vector" ? FieldType::Vector : type == "color" ? FieldType::Color : FieldType::Number, numbersOf(p["value"], one(1)) });
        }
        for (const JsonValue& l : (*json)["layers"].asArray())
        {
            Layer& layer = e.layers.emplace_back();
            layer.name = l["name"].asString();
            layer.on   = l["on"].asBool(true);
            layer.most = std::clamp(l["most"].asUint(1024), 64u, 65536u);
            for (const JsonValue& b : l["blocks"].asArray())
            {
                const BlockInfo* info = blockInfo(b["block"].asString());
                if (!info) { error = std::format("the layer '{}' has an unknown block '{}'", layer.name, b["block"].asString()); return std::nullopt; }
                Block& block = layer.blocks.emplace_back();
                block.info = info;
                block.on   = b["on"].asBool(true);
                for (const FieldInfo& f : info->fields) block.values.push_back(read(b[std::string(f.name)], f));
            }
        }
        return e;
    }

    std::string writeEffect(const Effect& e)
    {
        JsonValue::Object o;
        o["format"] = "AcheronEffect"; o["version"] = 1;
        o["duration"] = e.duration; o["loops"] = e.loops; o["prewarm"] = e.prewarm; o["range"] = e.range;
        if (e.feltLow > 0.0f || e.feltHigh > 0.0f) o["vibration"] = JsonValue::Object{ { "low", e.feltLow }, { "high", e.feltHigh }, { "seconds", e.feltSeconds }, { "radius", e.feltRadius } };
        JsonValue::Array parameters, layers;
        for (const Parameter& p : e.parameters) parameters.push_back(JsonValue(JsonValue::Object{ { "name", p.name }, { "type", typeName(p.type) }, { "value", numbers(p.value, partsOf(p.type)) } }));
        for (const Layer& l : e.layers)
        {
            JsonValue::Array blocks;
            for (const Block& b : l.blocks)
            {
                JsonValue::Object block;
                block["block"] = std::string(b.info->name);
                if (!b.on) block["on"] = false;
                for (usize i = 0; i < b.info->fields.size(); ++i) block[std::string(b.info->fields[i].name)] = write(b.values[i], b.info->fields[i]);
                blocks.push_back(JsonValue(std::move(block)));
            }
            layers.push_back(JsonValue(JsonValue::Object{ { "name", l.name }, { "on", l.on }, { "most", l.most }, { "blocks", JsonValue(std::move(blocks)) } }));
        }
        o["parameters"] = JsonValue(std::move(parameters));
        o["layers"]     = JsonValue(std::move(layers));
        return json::write(JsonValue(std::move(o)), true);
    }

    // ---- the shader ----------------------------------------------------------------------------------------------------------
    Program compileLayer(const Layer& layer)
    {
        Program out;
        if (layer.find("strip")) return out;
        std::string parts[3];  // Start, Move, Look
        for (usize bi = 0; bi < layer.blocks.size(); ++bi)
        {
            const Block& b = layer.blocks[bi];
            if (b.info->code.empty() || !counts(layer, b)) continue;
            std::string code(b.info->code);
            for (usize fi = 0; fi < b.info->fields.size(); ++fi)
            {
                const FieldInfo& f = b.info->fields[fi];
                const Value& v = b.values[fi];
                std::string with;
                if (f.type == FieldType::Flag) with = v.a.x != 0.0f ? "true" : "false";
                else if (f.type == FieldType::Choice) with = std::to_string(choiceIndex(f, v.text));
                else if (f.type == FieldType::Text) with = v.text;
                else if (hasNumbers(f.type))
                {
                    const char* get = f.type == FieldType::Number ? ".x" : ".xyz";
                    const bool overLife = v.kind == ValueKind::Curve && b.info->stage != Stage::Start;
                    const u32 at = out.size;
                    out.slots.push_back({ static_cast<u16>(bi), static_cast<u16>(fi), at, overLife });
                    if (overLife) { with = std::format("FxCurve({}u, t){}", at, get); out.size += kCurveSamples; }
                    else if (v.kind == ValueKind::Random)
                    {
                        // Each axis of a vector by itself; a colour as a whole.
                        with = f.type == FieldType::Vector ? std::format("lerp(FxValue({0}u).xyz, FxValue({1}u).xyz, FxRandom3(p.seed, {0}u))", at, at + 1) : std::format("lerp(FxValue({0}u){2}, FxValue({1}u){2}, FxRandom(p.seed, {0}u))", at, at + 1, get);
                        out.size += 2;
                    }
                    else { with = std::format("FxValue({}u){}", at, get); out.size += 1; }
                }
                const std::string name = "$" + std::string(f.name);
                for (usize i = code.find(name); i != std::string::npos; i = code.find(name, i + with.size()))
                {
                    const usize end = i + name.size();
                    if (end < code.size() && (std::isalnum(static_cast<u8>(code[end])))) { i = end - with.size(); continue; }
                    code.replace(i, name.size(), with);
                }
            }
            parts[b.info->stage == Stage::Start ? 0 : b.info->stage == Stage::Move ? 1 : 2] += "    " + code + "\n";
        }
        out.code = "#define ACHERON_EFFECT 1\n#include \"World/Particles.hlsl\"\n"
                   "void FxStart(inout GpuParticle p, FxEntity fx, inout float3 at, inout float3 speed, inout float3 world)\n{\n" + parts[0] +
                   "}\nvoid FxMove(inout GpuParticle p, FxEntity fx, float t, float dt, inout float3 force, inout float drag)\n{\n" + parts[1] +
                   "}\nvoid FxLook(GpuParticle p, FxEntity fx, float t, inout ParticleLook look)\n{\n" + parts[2] + "}\n";
        out.hash = hashOf(out.code);
        return out;
    }

    void fillValues(const Layer& layer, const Program& program, const ParameterOf& parameter, f32 time, std::vector<Vec4>& out)
    {
        out.assign(program.size - kFirstValue, Vec4{});
        for (const Program::Slot& s : program.slots)
        {
            const Value& v = layer.blocks[s.block].values[s.field];
            Vec4* to = &out[s.first - kFirstValue];
            if (s.overLife) for (u32 i = 0; i < kCurveSamples; ++i) to[i] = v.at(static_cast<f32>(i) / (kCurveSamples - 1));
            else if (v.kind == ValueKind::Random) { to[0] = v.a; to[1] = v.b; }
            else to[0] = v.kind == ValueKind::Curve ? v.at(time) : v.kind == ValueKind::Parameter ? times(parameter(v.text), v.a) : v.a;
        }
    }

    f32 longestLife(const Layer& layer, const ParameterOf& parameter)
    {
        if (const Block* strip = layer.find("strip")) return steady((*strip)["seconds"]).x;
        f32 most = 1.0f;
        for (const Block& b : layer.blocks)
        {
            if (!b.on || b.info->name != "life") continue;
            const Value& v = b.values[0];
            most = v.kind == ValueKind::Parameter ? parameter(v.text).x * v.a.x : v.kind == ValueKind::Random ? (std::max)(v.a.x, v.b.x) : v.a.x;
            if (v.kind == ValueKind::Curve) for (const Key& k : v.keys) most = (std::max)(most, k.value.x);
        }
        return (std::max)(most, 0.02f);
    }

    ParticleEmitterComponent lowerLayer(const Effect& effect, const Layer& layer, content::AssetDatabase* assets, i32& next)
    {
        ParticleEmitterComponent e;
        next = -1;
        e.maxParticles = layer.most;
        e.emissionRate = 0.0f;
        e.additive = true;
        e.opacity  = 1.0f;
        e.emissiveIntensity = 1.0f;
        e.shapeRadius = 0.01f;
        const auto asset = [&](const Value& v, reflect::AssetKind kind) { return assets && !v.text.empty() ? assets->resolve(v.text, kind) : 0; };
        const auto drawing = [&](const Block& b) { e.additive = b["blend"].text == "Glow"; e.lit = b["lit"].a.x != 0.0f; };
        if (const Block* b = layer.find("sprite"))
        {
            drawing(*b);
            e.flipbookCols = static_cast<u32>(std::clamp((*b)["columns"].a.x, 1.0f, 16.0f));
            e.flipbookRows = static_cast<u32>(std::clamp((*b)["rows"].a.x, 1.0f, 16.0f));
            e.flipbookFps  = (*b)["frames"].a.x;
            e.flipbookTexture.id = asset((*b)["texture"], reflect::AssetKind::Texture);
        }
        if (const Block* b = layer.find("trail")) { drawing(*b); e.ribbonMode = ParticleRibbonMode::ParticleTrail; }
        if (const Block* b = layer.find("mesh"))
        {
            e.additive    = (*b)["blend"].text == "Glow";
            e.mesh.id     = asset((*b)["mesh"], reflect::AssetKind::Mesh);
            e.material.id = asset((*b)["material"], reflect::AssetKind::Material);
            e.spinSpeed   = steady((*b)["spin"]).x;
        }
        if (const Block* b = layer.find("strip"))
        {
            drawing(*b);
            e.ribbonMode        = ParticleRibbonMode::EmitterStrip;
            e.ribbonBladeLength = steady((*b)["blade"]).x;
            e.lifetimeMin = e.lifetimeMax = steady((*b)["seconds"]).x;
            Vec4 from = one(1), to = one(1);
            f32 size0 = 0.1f, size1 = 0.1f;
            for (const Block& c : layer.blocks)
            {
                if (!c.on) continue;
                if (c.info->name == "colour" || c.info->name == "brightness") { from = times(from, steady(c.values[0], 0)); to = times(to, steady(c.values[0], 1)); }
                if (c.info->name == "size") size0 = size1 = steady(c.values[0]).x;
                if (c.info->name == "grow") { size0 *= steady(c.values[0], 0).x; size1 *= steady(c.values[0], 1).x; }
            }
            e.colorStart = { from.x, from.y, from.z }; e.colorEnd = { to.x, to.y, to.z };
            e.sizeStart = size0; e.sizeEnd = size1;
        }
        if (const Block* b = layer.find("collide"))
        {
            e.collisionEnabled = true;
            e.collisionBounce = steady((*b)["bounce"]).x; e.collisionFriction = steady((*b)["friction"]).x;
            e.collisionKillChance = steady((*b)["ends"]).x; e.collisionThickness = steady((*b)["thickness"]).x;
        }
        if (const Block* b = layer.find("light")) { e.emitLights = true; e.lightRange = steady((*b)["range"]).x; e.lightIntensity = steady((*b)["strength"]).x; }
        if (const Block* b = layer.find("fog")) { e.injectFog = true; e.fogDensity = steady((*b)["density"]).x; }
        for (const auto& [name, trigger] : { std::pair{ "atEnd", ParticleEventTrigger::OnDeath }, { "atHit", ParticleEventTrigger::OnCollision }, { "always", ParticleEventTrigger::OverLifetime } })
        {
            const Block* b = layer.find(name);
            if (!b) continue;
            for (usize i = 0; i < effect.layers.size(); ++i) if (effect.layers[i].name == (*b)["layer"].text && &effect.layers[i] != &layer && effect.layers[i].on && !effect.layers[i].find("strip")) next = static_cast<i32>(i);
            if (next < 0) continue;
            e.eventTrigger = trigger;
            e.eventSpawnCount = static_cast<u32>(std::clamp(steady((*b)["count"]).x, 1.0f, 16.0f));
            e.eventInheritVelocity = steady((*b)["inherit"]).x;
            if (trigger == ParticleEventTrigger::OverLifetime) e.eventInterval = steady((*b)["every"]).x;
        }
        return e;
    }

    // ---- the running ones ------------------------------------------------------------------------------------------------------
    std::vector<std::pair<std::string, Vec4>> readEffectValues(std::string_view text)
    {
        std::vector<std::pair<std::string, Vec4>> out;
        while (!text.empty())
        {
            const usize end = (std::min)(text.find(';'), text.size());
            const std::string_view one1 = text.substr(0, end);
            text.remove_prefix((std::min)(end + 1, text.size()));
            const usize eq = one1.find('=');
            if (eq == std::string_view::npos) continue;
            Vec4 v{};
            f32* to[4] = { &v.x, &v.y, &v.z, &v.w };
            const char* at = one1.data() + eq + 1;
            const char* stop = one1.data() + one1.size();
            u32 n = 0;
            for (; n < 4 && at < stop; ++n)
            {
                while (at < stop && *at == ' ') ++at;
                const auto r = std::from_chars(at, stop, *to[n]);
                if (r.ec != std::errc{}) break;
                at = r.ptr;
            }
            if (n == 1) v = one(v.x);
            if (n > 0) out.emplace_back(std::string(one1.substr(0, eq)), v);
        }
        return out;
    }

    void setEffectValue(EffectComponent& c, std::string_view name, const Vec4& value)
    {
        std::vector<std::pair<std::string, Vec4>> all = readEffectValues(c.values);
        const auto it = std::ranges::find_if(all, [&](const auto& p) { return p.first == name; });
        if (it != all.end()) it->second = value; else all.emplace_back(name, value);
        std::string text;
        for (const auto& [n, v] : all) text += std::format("{}{}={} {} {}", text.empty() ? "" : ";", n, v.x, v.y, v.z);
        c.values = std::move(text);
    }

    void updateEffects(Scene& scene, content::AssetDatabase& assets, f32 dt, bool remove, std::span<const DVec3> viewers)
    {
        std::vector<EntityId> over;
        scene.registry().each<EffectComponent, TransformComponent>([&](EntityId id, EffectComponent& c, TransformComponent& tr) {
            const content::EffectAsset* asset = assets.effect(c.effect.id);
            if (!asset || !asset->effect) { c.state = nullptr; return; }
            const Effect& e = *asset->effect;
            if (!c.state || c.state.use_count() > 1) { const u32 g = c.state ? c.state->generation + 1 : 0; c.state = std::make_shared<EffectState>(); c.state->generation = g; }  // a copy starts anew
            EffectState& s = *c.state;
            if (s.effect != c.effect.id || s.revision != asset->revision)
            {
                if (s.effect != c.effect.id || c.restart) { s.time = 0.0f; s.ended = false; }
                std::vector<LayerState> old = std::move(s.layers);
                s.layers.clear();
                for (usize i = 0; i < e.layers.size(); ++i)
                {
                    LayerState& l = s.layers.emplace_back();
                    if (i < old.size() && s.effect == c.effect.id) 
                    {
                        l.carry = old[i].carry; l.quiet = old[i].quiet;
                        if (old[i].ready) { l.before = old[i].program; l.beforeOf = s.doc; }
                        else { l.before = old[i].before; l.beforeOf = old[i].beforeOf; }
                    }
                    l.emitter = lowerLayer(e, e.layers[i], &assets, l.next);
                    l.program = asset->programs[i];
                    if (l.before && (l.before->hash == l.program->hash || l.program->code.empty() || i >= l.beforeOf->layers.size())) { l.ready = l.before->hash == l.program->hash; l.before = nullptr; }
                    l.on      = e.layers[i].on;
                    l.strip   = l.program->code.empty();
                    if (const Block* t = e.layers[i].find("trail")) l.trail = steady((*t)["seconds"]).x;
                }
                for (const LayerState& l : s.layers) if (l.next >= 0) s.layers[static_cast<usize>(l.next)].receives = true;
                s.doc      = asset->effect;
                s.effect   = c.effect.id;
                s.revision = asset->revision;
                s.prewarm  = e.prewarm;
                if (s.time == 0.0f && e.loops) s.time = e.prewarm;
                s.seed     = static_cast<u32>(id.pack() * 2654435761u) | 1u;
                s.valuesText.clear(); s.values.clear();
            }
            if (c.restart)
            {
                c.restart = false;
                s.time = e.loops ? e.prewarm : 0.0f; s.ended = s.felt = false; ++s.generation;
                for (LayerState& l : s.layers) { l.carry = 0.0f; l.quiet = 1e6f; l.emitter.pendingBurst = 0; }
            }
            if (s.valuesText != c.values) { s.valuesText = c.values; s.values = readEffectValues(c.values); }
            const ParameterOf parameter = [&](const std::string& name) {
                for (const auto& [n, v] : s.values) if (n == name) return v;
                const Parameter* p = e.parameter(name);
                return p ? p->value : one(1); };

            const DVec3 at = tr.worldPosition;
            Vec3 moved = s.placed ? (at - s.at).toFloat() : Vec3{};
            if (moved.lengthSq() > 400.0f) moved = {};  // it was put elsewhere
            s.at = at; s.placed = true;
            if (dt > 0.0f) s.speed = moved / dt;
            s.scale = (std::max)(c.scale, 0.001f);
            const bool inRange = e.range <= 0.0f || viewers.empty() || std::ranges::any_of(viewers, [&](const DVec3& v) { return (at - v).lengthSq() < static_cast<f64>(e.range) * e.range; });
            const f32 before = s.time;
            const bool runs = c.playing && !s.ended && inRange;
            if (runs) s.time += dt;
            const auto round = [&](f32 time) { return e.loops ? static_cast<u32>(time / e.duration) : 0u; };
            if (runs && remove && (e.feltLow > 0.0f || e.feltHigh > 0.0f) && (!s.felt || round(s.time) != round(before)))
            {
                world::vibrate(scene, { .low = e.feltLow, .high = e.feltHigh, .seconds = e.feltSeconds, .radius = e.feltRadius * s.scale, .at = at });
                s.felt = true;
            }
            const f32 part = e.loops ? std::fmod(s.time, e.duration) / e.duration : (std::min)(s.time / e.duration, 1.0f);
            if (!e.loops && s.time >= e.duration) s.ended = true;
            const f32 active = e.loops ? dt : (std::max)((std::min)(s.time, e.duration) - (std::min)(before, e.duration), 0.0f);

            bool quiet = true;
            for (usize i = 0; i < s.layers.size(); ++i)
            {
                LayerState& l = s.layers[i];
                const Layer& layer = e.layers[i];
                l.moved += moved;
                l.life = longestLife(layer, parameter);
                if (!l.strip) fillValues(layer, *l.program, parameter, part, l.values);
                if (l.ready) l.before = nullptr;
                if (l.before) fillValues(l.beforeOf->layers[i], *l.before, parameter, part, l.beforeValues);
                l.emitter.playing = l.on && (!l.strip || (runs && !s.ended));
                l.perSecond = 0.0f;
                u32 count = 0;
                if (l.on && runs && !l.strip)
                {
                    for (usize bi = 0; bi < layer.blocks.size(); ++bi)
                    {
                        const Block& b = layer.blocks[bi];
                        if (!b.on || b.info->stage != Stage::Spawn) continue;
                        if (b.info->name == "rate") { const f32 r = (std::max)(now(b.values[0], parameter, part, s.seed), 0.0f) * c.rate; l.perSecond += r; l.carry += r * active; }
                        else if (b.info->name == "distance") { l.metres += moved.length(); const f32 each1 = (std::max)(now(b.values[0], parameter, part, s.seed), 0.0f) * c.rate; if (each1 > 0.0f) { l.carry += l.metres * each1; } l.metres = 0.0f; }
                        else if (dt > 0.0f)
                        {
                            const f32 first = now(b.values[1], parameter, part, s.seed), every = now(b.values[2], parameter, part, s.seed);
                            // How often it was due until a time of the effect.
                            const auto due = [&](f32 time) -> i64 {
                                const auto inRound = [&](f32 t) -> i64 { return t < first ? 0 : every > 0.001f ? 1 + static_cast<i64>((t - first) / every) : 1; };
                                if (time < 0.0f) return 0;
                                if (!e.loops) return inRound((std::min)(time, e.duration));
                                return static_cast<i64>(round(time)) * inRound(e.duration - 1e-4f) + inRound(std::fmod(time, e.duration)); };
                            const i64 times1 = due(s.time) - (before <= 0.0f ? 0 : due(before));
                            for (i64 k = 0; k < (std::min)(times1, i64{ 64 }); ++k) count += static_cast<u32>((std::max)(now(b.values[0], parameter, part, s.seed) * c.rate + 0.5f, 0.0f));
                        }
                    }
                    if (l.carry >= 1.0f) { const u32 whole = static_cast<u32>((std::min)(l.carry, 65536.0f)); l.carry -= std::floor(l.carry); count += whole; }
                }
                if (l.emitter.pendingBurst > 0) l.quiet = 0.0f;  // its shader is still being compiled
                if (count > 0) { l.emitter.pendingBurst = (std::min)(l.emitter.pendingBurst + count, layer.most); l.quiet = 0.0f; }
                else if (l.emitter.pendingBurst == 0) l.quiet += dt;
                f32 life = l.life;
                if (l.receives) for (const LayerState& o : s.layers) if (o.next == static_cast<i32>(i) && o.quiet < o.life) { l.quiet = 0.0f; }
                if (l.on && l.quiet < life + 0.1f) quiet = false;
            }
            c.done = s.ended && quiet;
            if (c.done && remove && c.removeWhenDone) over.push_back(id);
        });
        for (const EntityId e : over) scene.destroyEntity(e);
    }

    // ---- assets ----------------------------------------------------------------------------------------------------------------
    bool updateEffectAsset(content::AssetDatabase& assets, u64 id, const std::string& text, std::string& error)
    {
        content::EffectAsset* a = assets.effect(id);
        if (!a) { error = "there is no such effect"; return false; }
        std::optional<Effect> e = readEffect(text, error);
        if (!e) return false;
        a->json = text;
        std::vector<std::shared_ptr<const Program>> programs;
        for (const Layer& l : e->layers) programs.push_back(std::make_shared<const Program>(compileLayer(l)));
        a->programs = std::move(programs);
        a->effect   = std::make_shared<const Effect>(std::move(*e));
        ++a->revision;
        assets.effectChanged();
        return true;
    }

    u64 loadEffectFile(content::AssetDatabase& assets, const std::string& path)
    {
        std::error_code ec;
        std::string file = path;
        if (!std::filesystem::exists(file, ec)) file = assets.contentRoot() + path;
        std::ifstream f(file, std::ios::binary);
        if (!f) return 0;
        const std::string text{ std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>() };
        const u64 id = assets.addEffect(path, {});
        std::string error;
        if (!updateEffectAsset(assets, id, text, error)) ACH_LOG_WARN("Effects", "'{}': {}", path, error);
        return id;
    }

    EntityId playEffect(Scene& scene, u64 effect, const DVec3& at, const Quat& turn, EntityId parent, f32 scale)
    {
        const EntityId e = scene.createEntity("Effect", parent);
        TransformComponent& t = scene.transform(e);
        t.position = at;
        t.rotation = turn;
        EffectComponent& c = scene.registry().emplace<EffectComponent>(e);
        c.effect.id = effect;
        c.scale = scale;
        c.removeWhenDone = true;
        scene.updateTree(e);
        return e;
    }

    // ---- samples -----------------------------------------------------------------------------------------------------------------
    Effect sampleEffect(std::string_view name)
    {
        const auto block = [](std::string_view what, std::initializer_list<std::pair<std::string_view, Value>> values = {}) { Block b = makeBlock(what); for (const auto& [n, v] : values) b[n] = v; return b; };
        const auto text = [](const char* t) { Value v; v.text = t; return v; };
        const auto param = [](const char* n, Vec4 k = one(1)) { Value v; v.kind = ValueKind::Parameter; v.text = n; v.a = k; return v; };
        const Value smooth = curve({ { 0, one(0) }, { 0.2f, one(0.6f) }, { 0.5f, one(1) }, { 0.8f, one(0.6f) }, { 1, one(0) } });
        Effect e;
        if (name == "Fire")
        {
            e.prewarm = 1.0f;
            e.parameters = { { "size", FieldType::Number, one(1) }, { "tint", FieldType::Color, one(1) } };
            e.layers.push_back({ "Flames", true, 512, { block("rate", { { "perSecond", number(130) } }), block("life", { { "seconds", between(0.45f, 1.0f) } }), block("size", { { "metres", param("size", one(0.26f)) } }),
                block("disc", { { "radius", param("size", one(0.28f)) } }), block("cone", { { "speed", between(1.1f, 2.4f) }, { "angle", number(12) } }), block("noise", { { "strength", number(3.0f) }, { "detail", number(1.3f) }, { "change", number(2) } }), block("drag", { { "amount", number(0.6f) } }),
                block("sprite", { { "columns", number(8) }, { "rows", number(8) } }), block("colour", { { "is", curve({ { 0, { 1.0f, 0.75f, 0.32f, 1 } }, { 0.4f, { 1.0f, 0.36f, 0.07f, 1 } }, { 1, { 0.45f, 0.05f, 0.01f, 1 } } }) } }), block("colour", { { "is", param("tint") } }), block("brightness", { { "is", number(5) } }),
                block("opacity", { { "is", smooth } }), block("grow", { { "times", curve({ { 0, one(0.55f) }, { 0.35f, one(1) }, { 1, one(0.35f) } }) } }), block("turn"), block("light", { { "range", number(7) }, { "strength", number(0.35f) } }) } });
            e.layers.push_back({ "Embers", true, 256, { block("rate", { { "perSecond", number(28) } }), block("life", { { "seconds", between(1.0f, 2.6f) } }), block("size", { { "metres", between(0.008f, 0.02f) } }), block("disc", { { "radius", param("size", one(0.25f)) } }),
                block("cone", { { "speed", between(1.5f, 3.5f) }, { "angle", number(20) } }), block("noise", { { "strength", number(7) }, { "detail", number(1.6f) } }), block("drag", { { "amount", number(0.7f) } }), block("force", { { "push", fixed({ 0, 1.2f, 0, 0 }) } }), block("wind", { { "catches", number(0.4f) } }),
                block("sprite"), block("colour", { { "is", curve({ { 0, { 1, 0.6f, 0.2f, 1 } }, { 1, { 1, 0.12f, 0.02f, 1 } } }) } }), block("brightness", { { "is", number(26) } }), block("opacity", { { "is", smooth } }), block("stretch", { { "seconds", number(0.02f) } }), block("flicker") } });
            e.layers.push_back({ "Smoke", true, 256, { block("rate", { { "perSecond", number(16) } }), block("life", { { "seconds", between(2.2f, 4.0f) } }), block("size", { { "metres", param("size", one(0.75f)) } }), block("offset", { { "by", fixed({ 0, 1.1f, 0, 0 }) } }), block("disc", { { "radius", param("size", one(0.2f)) } }),
                block("cone", { { "speed", between(0.9f, 1.5f) }, { "angle", number(10) } }), block("noise", { { "strength", number(0.9f) }, { "detail", number(0.6f) } }), block("drag", { { "amount", number(0.25f) } }), block("wind", { { "catches", number(0.25f) } }),
                block("sprite", { { "blend", text("Smoke") }, { "columns", number(8) }, { "rows", number(8) } }), block("colour", { { "is", fixed({ 0.12f, 0.11f, 0.10f, 1 }) } }), block("opacity", { { "is", curve({ { 0, one(0) }, { 0.25f, one(0.32f) }, { 1, one(0) } }) } }), block("grow", { { "times", curve({ { 0, one(0.35f) }, { 1, one(1.5f) } }) } }), block("turn") } });
        }
        else if (name == "Smoke")
        {
            e.prewarm = 3.0f;
            e.parameters = { { "size", FieldType::Number, one(1) }, { "colour", FieldType::Color, { 0.62f, 0.61f, 0.60f, 1 } } };
            e.layers.push_back({ "Smoke", true, 384, { block("rate", { { "perSecond", number(48) } }), block("life", { { "seconds", between(3.0f, 5.5f) } }), block("size", { { "metres", param("size", one(0.8f)) } }), block("disc", { { "radius", param("size", one(0.35f)) } }),
                block("cone", { { "speed", between(0.9f, 1.8f) }, { "angle", number(14) } }), block("noise", { { "strength", number(1.1f) }, { "detail", number(0.5f) } }), block("drag", { { "amount", number(0.2f) } }), block("wind", { { "catches", number(0.3f) } }),
                block("sprite", { { "blend", text("Smoke") }, { "columns", number(8) }, { "rows", number(8) } }), block("colour", { { "is", param("colour") } }), block("opacity", { { "is", curve({ { 0, one(0) }, { 0.12f, one(0.55f) }, { 0.6f, one(0.35f) }, { 1, one(0) } }) } }), block("grow", { { "times", curve({ { 0, one(0.4f) }, { 1, one(1.8f) } }) } }), block("turn") } });
        }
        else if (name == "Sparks")
        {
            e.loops = false; e.duration = 0.2f;
            e.parameters = { { "colour", FieldType::Color, { 1.0f, 0.62f, 0.22f, 1 } }, { "count", FieldType::Number, one(70) } };
            e.layers.push_back({ "Sparks", true, 256, { block("burst", { { "count", param("count") } }), block("life", { { "seconds", between(0.35f, 1.1f) } }), block("size", { { "metres", between(0.010f, 0.022f) } }), block("cone", { { "speed", between(2.5f, 9) }, { "angle", number(55) } }),
                block("gravity"), block("drag", { { "amount", number(0.8f) } }), block("collide", { { "bounce", number(0.45f) }, { "friction", number(0.3f) } }), block("sprite"), block("colour", { { "is", param("colour") } }),
                block("brightness", { { "is", curve({ { 0, one(40) }, { 0.5f, one(18) }, { 1, one(3) } }) } }), block("opacity", { { "is", curve({ { 0, one(1) }, { 0.7f, one(1) }, { 1, one(0) } }) } }), block("stretch", { { "seconds", number(0.03f) } }), block("light", { { "range", number(3) }, { "strength", number(0.1f) } }) } });
            e.layers.push_back({ "Flash", true, 64, { block("burst", { { "count", number(3) } }), block("life", { { "seconds", number(0.09f) } }), block("size", { { "metres", between(0.12f, 0.3f) } }), block("sprite"), block("colour", { { "is", param("colour") } }), block("brightness", { { "is", number(14) } }),
                block("opacity", { { "is", curve({ { 0, one(1) }, { 1, one(0) } }) } }), block("light", { { "range", number(6) }, { "strength", number(1.5f) } }) } });
        }
        else if (name == "MagicHit")
        {
            e.loops = false; e.duration = 0.35f;
            e.parameters = { { "colour", FieldType::Color, { 0.08f, 0.28f, 1.0f, 1 } }, { "size", FieldType::Number, one(1) } };
            e.layers.push_back({ "Flash", true, 64, { block("burst", { { "count", number(5) } }), block("life", { { "seconds", between(0.10f, 0.2f) } }), block("size", { { "metres", param("size", one(0.7f)) } }), block("sprite"), block("colour", { { "is", param("colour") } }), block("brightness", { { "is", number(16) } }),
                block("opacity", { { "is", curve({ { 0, one(1) }, { 1, one(0) } }) } }), block("grow", { { "times", curve({ { 0, one(0.4f) }, { 1, one(1.2f) } }) } }), block("light", { { "range", number(10) }, { "strength", number(1.2f) } }) } });
            e.layers.push_back({ "Shards", true, 128, { block("burst", { { "count", number(30) } }), block("life", { { "seconds", between(0.7f, 1.4f) } }), block("size", { { "metres", between(0.015f, 0.045f) } }), block("sphere", { { "radius", param("size", one(0.15f)) }, { "shell", number(1) } }), block("outward", { { "speed", between(2.5f, 7) } }),
                block("gravity", { { "pull", fixed({ 0, -7, 0, 0 }) } }), block("drag", { { "amount", number(0.6f) } }), block("collide", { { "bounce", number(0.5f) } }), block("trail", { { "seconds", number(0.25f) } }), block("colour", { { "is", param("colour") } }), block("brightness", { { "is", number(7) } }), block("opacity", { { "is", curve({ { 0, one(1) }, { 0.6f, one(1) }, { 1, one(0) } }) } }),
                block("atHit", { { "layer", text("Dust") }, { "count", number(3) }, { "inherit", number(0.2f) } }) } });
            e.layers.push_back({ "Dust", true, 512, { block("life", { { "seconds", between(0.4f, 0.9f) } }), block("size", { { "metres", between(0.008f, 0.02f) } }), block("cone", { { "speed", between(0.5f, 2) }, { "angle", number(60) } }), block("drag", { { "amount", number(1.5f) } }), block("noise", { { "strength", number(4) } }),
                block("sprite"), block("colour", { { "is", param("colour") } }), block("brightness", { { "is", number(8) } }), block("opacity", { { "is", smooth } }) } });
            e.layers.push_back({ "Swirl", true, 1024, { block("rate", { { "perSecond", number(1500) } }), block("life", { { "seconds", between(0.5f, 1.1f) } }), block("size", { { "metres", between(0.01f, 0.03f) } }), block("disc", { { "radius", param("size", one(0.7f)) }, { "inner", number(0.7f) } }), block("push", { { "speed", between({ 0, 0.4f, 0, 0 }, { 0, 2.2f, 0, 0 }) } }),
                block("vortex", { { "swirl", number(22) }, { "pull", number(12) }, { "radius", number(2) } }), block("drag", { { "amount", number(1.6f) } }), block("sprite"), block("colour", { { "is", param("colour") } }), block("brightness", { { "is", number(3.5f) } }), block("opacity", { { "is", smooth } }), block("stretch", { { "seconds", number(0.03f) } }) } });
        }
        else  // what New Effect starts with
        {
            e.layers.push_back({ "Layer 1", true, 1024, { block("rate"), block("life"), block("size"), block("cone"), block("sprite"), block("colour", { { "is", fixed({ 1, 0.6f, 0.2f, 1 }) } }), block("brightness"), block("opacity") } });
        }
        return e;
    }
}
