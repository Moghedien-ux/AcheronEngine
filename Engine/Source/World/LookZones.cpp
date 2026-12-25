// T26.2: looks by place, by hour and by the story.
#include <Acheron/Core/Logger.h>
#include <Acheron/World/LookZones.h>
#include <Acheron/World/Scene.h>
#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <format>

namespace acheron::world
{
    using reflect::FieldInfo;
    using reflect::FieldType;

    namespace
    {
        // Time and weather say themselves what they are; a zone has its hours and its weather.
        constexpr std::array<std::string_view, 12> kNot{ "timeOfDayEnabled", "timeOfDay", "dayLengthMinutes", "latitude", "dayOfYear", "weatherEnabled", "weatherState",
                                                         "weatherTransitionSeconds", "weatherKind", "weatherVolume", "colorGradePreset", "shadowDistance" };
        // As WeatherSystem::applyToEnvironment sets them.
        constexpr std::array<std::string_view, 10> kWeathers{ "cloudCoverage", "cloudType", "cloudDensity", "cirrusCoverage", "fogDensityV", "fogDensity", "fogNoise", "fogAlbedo", "cloudWind", "fogFalloff" };

        const reflect::TypeInfo& sunType()
        {
            static const reflect::TypeInfo type = [] {
                reflect::TypeInfo t;
                t.name = "LookSun";
                t.size = sizeof(LookSun);
                FieldInfo f;
                f.name = "sunIntensity"; f.label = "Sun Brightness"; f.type = FieldType::Float; f.offset = offsetof(LookSun, sunIntensity); f.max = 100.0f; f.speed = 0.01f;
                f.tooltip = "Of the sun or the moon: * 0.5 is half as bright.";
                t.fields.push_back(f);
                f.name = "sunTint"; f.label = "Sun Tint"; f.type = FieldType::Color; f.offset = offsetof(LookSun, sunTint); f.max = 8.0f;
                f.tooltip = "The color of its light is multiplied by it.";
                t.fields.push_back(f);
                return t;
            }();
            return type;
        }

        std::string_view trimmed(std::string_view s)
        {
            while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
            while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
            return s;
        }
        bool same(std::string_view a, std::string_view b)
        {
            return a.size() == b.size() && std::ranges::equal(a, b, [](char x, char y) { return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y)); });
        }
        bool number(std::string_view s, f32& out)
        {
            s = trimmed(s);
            if (!s.empty() && s.front() == '+') s.remove_prefix(1);
            const auto r = std::from_chars(s.data(), s.data() + s.size(), out);
            return r.ec == std::errc{} && r.ptr == s.data() + s.size() && std::isfinite(out);
        }
        bool isVector(FieldType t) { return t == FieldType::Vec3 || t == FieldType::Color; }
        bool isNumber(FieldType t) { return t == FieldType::Float || t == FieldType::Int; }
        f32 smooth(f32 x) { return x * x * (3.0f - 2.0f * x); }
    }

    const std::vector<LookField>& lookFields()
    {
        static const std::vector<LookField> all = [] {
            std::vector<LookField> out;
            for (const FieldInfo& f : sunType().fields) out.push_back({ &f, true, false });
            if (const reflect::TypeInfo* env = reflect::TypeRegistry::instance().find("Environment"))
                for (const FieldInfo& f : env->fields)
                    if (!f.isArray && !f.hidden && (isNumber(f.type) || isVector(f.type) || f.type == FieldType::Bool || f.type == FieldType::Enum) && std::ranges::find(kNot, f.name) == kNot.end())
                        out.push_back({ &f, false, std::ranges::find(kWeathers, f.name) != kWeathers.end() });
            return out;
        }();
        return all;
    }

    std::optional<LookChange> readLookChange(std::string_view line, std::string& error)
    {
        const usize at = line.find_first_of("=+*");
        if (at == std::string_view::npos) { error = "it has no =, + or *"; return {}; }
        const std::string_view name = trimmed(line.substr(0, at)), rest = trimmed(line.substr(at + 1));
        LookChange c;
        c.how = line[at] == '=' ? LookChange::How::Set : line[at] == '+' ? LookChange::How::Add : LookChange::How::Times;
        for (const LookField& f : lookFields()) if (same(name, f.info->name) || same(name, f.info->label)) { c.field = &f; break; }
        if (!c.field) { error = std::format("the Environment has no '{}' that a zone can change", name); return {}; }
        const FieldInfo& f = *c.field->info;
        const auto wrong = [&](const char* what) -> std::optional<LookChange> { error = std::format("'{}' is not {}", rest, what); return {}; };
        if (f.type == FieldType::Bool || f.type == FieldType::Enum)
        {
            if (c.how != LookChange::How::Set) { error = std::format("{} can only be set with =", f.name); return {}; }
            if (f.type == FieldType::Bool)
            {
                if (same(rest, "true") || same(rest, "on") || rest == "1") c.value.x = 1.0f;
                else if (!same(rest, "false") && !same(rest, "off") && rest != "0") return wrong("true or false");
            }
            else
            {
                usize i = 0;
                while (i < f.enumNames.size() && !same(rest, f.enumNames[i])) ++i;
                if (i == f.enumNames.size()) return wrong("one of its choices");
                c.value.x = static_cast<f32>(i);
            }
            return c;
        }
        if (isVector(f.type))
        {
            if (rest.size() > 2 && rest.front() == '(' && rest.back() == ')')
            {
                const std::string_view in = rest.substr(1, rest.size() - 2);
                const usize a = in.find(','), b = a == std::string_view::npos ? a : in.find(',', a + 1);
                if (b == std::string_view::npos || !number(in.substr(0, a), c.value.x) || !number(in.substr(a + 1, b - a - 1), c.value.y) || !number(in.substr(b + 1), c.value.z)) return wrong("three numbers");
            }
            else if (number(rest, c.value.x)) c.value.y = c.value.z = c.value.x;
            else return wrong("a color: (1, 0.9, 0.8)");
            return c;
        }
        if (!number(rest, c.value.x)) return wrong("a number");
        return c;
    }

    std::string writeLookChange(const LookChange& c)
    {
        if (!c.field) return {};
        const FieldInfo& f = *c.field->info;
        const char* how = c.how == LookChange::How::Set ? "=" : c.how == LookChange::How::Add ? "+" : "*";
        if (f.type == FieldType::Bool) return std::format("{} = {}", f.name, c.value.x > 0.5f);
        if (f.type == FieldType::Enum) return std::format("{} = {}", f.name, f.enumNames[(std::min)(static_cast<usize>(c.value.x), f.enumNames.size() - 1)]);
        if (isVector(f.type)) return std::format("{} {} ({}, {}, {})", f.name, how, c.value.x, c.value.y, c.value.z);
        return std::format("{} {} {}", f.name, how, c.value.x);
    }

    f32 zoneDepth(ZoneShape shape, const Vec3& size, f32 radius, const Mat4& world, const Vec3& place) noexcept
    {
        if (shape == ZoneShape::Everywhere) return 1e9f;
        const Vec3 p = world.inverse().transformPoint(place);
        const f32 sx = world.transformVector({ 1, 0, 0 }).length(), sz = world.transformVector({ 0, 0, 1 }).length();
        if (shape == ZoneShape::Sphere) return (radius - p.length()) * sx;
        return std::abs(p.y) > size.y * 0.5f ? 0.0f : (std::min)((size.x * 0.5f - std::abs(p.x)) * sx, (size.z * 0.5f - std::abs(p.z)) * sz);
    }

    f32 hourWeight(f32 from, f32 to, f32 fade, f32 hour) noexcept
    {
        if (to - from >= 24.0f) return 1.0f;
        const auto wrap = [](f32 h) { h = std::fmod(h, 24.0f); return h < 0.0f ? h + 24.0f : h; };
        const f32 length = wrap(to - from), after = wrap(hour - from);
        if (after <= length) return 1.0f;
        const f32 away = (std::min)(after - length, 24.0f - after);  // since its end, until it begins
        return fade > 0.0f ? (std::max)(1.0f - away / fade, 0.0f) : 0.0f;
    }

    void LookZones::update(Scene& scene, const Vec3& eye, f32 hour, f32 dt, bool atOnce, bool playing, u32 selected)
    {
        for (Now& n : m_now) n.zone = nullptr;
        scene.registry().each<LookZoneComponent, TransformComponent>([&](ecs::EntityId e, LookZoneComponent& z, TransformComponent& t) {
            f32 w = z.enabled && (z.when.empty() || (playing ? z.holds : selected == e.index + 1)) ? hourWeight(z.fromHour, z.toHour, z.hourFade, hour) : 0.0f;
            if (w > 0.0f)
            {
                const f32 depth = zoneDepth(z.shape, z.size, z.radius, t.world, eye);
                w = depth <= 0.0f ? 0.0f : z.fade > 0.0f ? w * (std::min)(depth / z.fade, 1.0f) : w;
            }
            auto n = std::ranges::find(m_now, e, &Now::entity);
            if (n == m_now.end())
            {
                if (w <= 0.0f) return;
                m_now.push_back({ e });
                n = m_now.end() - 1;
            }
            n->zone     = &z;
            n->priority = z.priority;
            n->target   = w;
            const f32 most = atOnce || z.seconds <= 0.0f ? 1.0f : dt / z.seconds;
            n->shown += std::clamp(w - n->shown, -most, most);
        });
        std::erase_if(m_now, [](const Now& n) { return !n.zone || (n.target <= 0.0f && n.shown <= 0.0f); });
        std::ranges::sort(m_now, [](const Now& a, const Now& b) { return a.priority != b.priority ? a.priority < b.priority : a.entity.index < b.entity.index; });
        m_weather = 0;
        for (const Now& n : m_now) if (n.target >= 0.5f && n.zone->weather.isValid()) { m_weather = n.zone->weather.id; m_weatherSeconds = n.zone->seconds; }
    }

    void LookZones::apply(EnvironmentComponent& env, LookSun& sun, bool weathers)
    {
        for (const Now& n : m_now)
        {
            const f32 w = smooth(std::clamp(n.shown, 0.0f, 1.0f));
            if (w <= 0.0f) continue;
            for (const std::string& line : n.zone->changes)
            {
                auto known = m_read.find(line);
                if (known == m_read.end())
                {
                    std::string error;
                    known = m_read.emplace(line, readLookChange(line, error)).first;
                    if (!error.empty() && !trimmed(line).empty()) ACH_LOG_WARN("World", "Look Zone: '{}': {}", line, error);
                }
                if (!known->second || known->second->field->weathers != weathers) continue;
                const LookChange& c = *known->second;
                const FieldInfo& f = *c.field->info;
                void* object = c.field->sun ? static_cast<void*>(&sun) : static_cast<void*>(&env);
                const auto to = [&](f32 now, f32 v) {
                    const f32 goal = c.how == LookChange::How::Set ? v : c.how == LookChange::How::Add ? now + v : now * v;
                    return now + ((f.min < f.max ? std::clamp(goal, f.min, f.max) : goal) - now) * w;
                };
                if (f.type == FieldType::Float) f.ref<f32>(object) = to(f.ref<f32>(object), c.value.x);
                else if (isVector(f.type)) { Vec3& v = f.ref<Vec3>(object); v = { to(v.x, c.value.x), to(v.y, c.value.y), to(v.z, c.value.z) }; }
                else if (w >= 0.5f)
                {
                    if (f.type == FieldType::Bool) f.ref<bool>(object) = c.value.x > 0.5f;
                    else if (f.type == FieldType::Enum) f.ref<i32>(object) = static_cast<i32>(c.value.x);
                    else f.ref<i32>(object) = static_cast<i32>(std::lround(c.how == LookChange::How::Set ? c.value.x : c.how == LookChange::How::Add ? static_cast<f32>(f.ref<i32>(object)) + c.value.x : static_cast<f32>(f.ref<i32>(object)) * c.value.x));
                }
            }
        }
    }

    std::string checkLookZones()
    {
        const auto near1 = [](f32 a, f32 b) { return std::abs(a - b) < 1e-3f; };
        // ---- lines ----
        if (lookFields().size() < 50) return std::format("only {} values can be changed", lookFields().size());
        for (const LookField& f : lookFields())
            for (const LookChange::How how : { LookChange::How::Set, LookChange::How::Add, LookChange::How::Times })
            {
                const bool only = f.info->type == FieldType::Bool || f.info->type == FieldType::Enum;
                if (only && how != LookChange::How::Set) continue;
                const LookChange c{ &f, how, only ? Vec3{ 1, 0, 0 } : isVector(f.info->type) ? Vec3{ 0.5f, -2.25f, 3.0f } : Vec3{ -0.75f, 0, 0 } };
                std::string error;
                const std::optional<LookChange> back = readLookChange(writeLookChange(c), error);
                if (!back || back->field != &f || back->how != how || back->value.x != c.value.x || back->value.y != c.value.y || back->value.z != c.value.z) return std::format("'{}' is not read as it was written: {}", writeLookChange(c), error);
            }
        for (const char* bad : { "exposure", "exposure = bright", "nothing = 1", "clouds + 1", "clouds = maybe", "fogAlbedo = (1, 2)", "timeOfDay = 3", "tonemapCurve = Soft", "= 1", "" })
            if (std::string error; readLookChange(bad, error) || error.empty()) return std::format("'{}' is taken for a change", bad);
        if (std::string error; !readLookChange("Exposure (EV) + 0.5", error) || !readLookChange(" SATURATION*.5 ", error)) return "the names of the inspector are not known: " + error;

        // ---- hours ----
        if (!near1(hourWeight(0, 24, 1, 3), 1) || !near1(hourWeight(6, 9, 1, 7), 1) || !near1(hourWeight(6, 9, 1, 5.5f), 0.5f) || !near1(hourWeight(6, 9, 1, 9.25f), 0.75f) || !near1(hourWeight(6, 9, 1, 12), 0) ||
            !near1(hourWeight(22, 5, 2, 23), 1) || !near1(hourWeight(22, 5, 2, 0), 1) || !near1(hourWeight(22, 5, 2, 6), 0.5f) || !near1(hourWeight(22, 5, 2, 21), 0.5f) || !near1(hourWeight(22, 5, 0, 5.01f), 0))
            return "the hours of a zone are wrong";

        // ---- places, order, time ----
        Scene scene;
        const auto zone = [&](const char* name, const Vec3& at, i32 priority, std::vector<std::string> changes) -> LookZoneComponent& {
            const ecs::EntityId e = scene.createEntity(name);
            scene.transform(e).position = at;
            auto& z = scene.registry().emplace<LookZoneComponent>(e);
            z.size = { 20, 10, 20 };
            z.fade = 4.0f;
            z.seconds = 0.0f;
            z.priority = priority;
            z.changes = std::move(changes);
            return z;
        };
        (void)zone("Wide", { 0, 0, 0 }, 0, { "exposure + 1", "gradeSaturation = 0.5", "cloudCoverage = 0.9", "sunIntensity * 0.5", "clouds = false" });
        (void)zone("Inner", { 6, 0, 0 }, 5, { "exposure + 1", "gradeSaturation * 0.5", "sunTint = (1, 0, 0)" });
        zone("Evening", { 100, 0, 0 }, 0, { "exposure = 3" }).fromHour = 18.0f;
        zone("Told", { 200, 0, 0 }, 0, { "exposure = 3" }).when = "enemies > 0";
        scene.updateTransforms();
        const auto look = [&](LookZones& zones, const Vec3& eye, f32 hour, f32 dt, bool atOnce, LookSun& sun) {
            EnvironmentComponent env;
            zones.update(scene, eye, hour, dt, atOnce);
            zones.apply(env, sun, false);
            env.cloudCoverage = 0.2f;  // the weather
            zones.apply(env, sun, true);
            return env;
        };
        LookZones z;
        LookSun s;
        EnvironmentComponent e = look(z, { -50, 0, 0 }, 12, 0.1f, false, s);
        if (z.active() != 0 || e.exposureEV != 0.0f || e.cloudCoverage != 0.2f) return "a zone counts outside of it";
        e = look(z, { -5, 0, 0 }, 12, 0.1f, false, s);
        if (!near1(e.exposureEV, 1) || !near1(e.gradeSaturation, 0.5f) || !near1(e.cloudCoverage, 0.9f) || !near1(s.sunIntensity, 0.5f) || e.volumetricClouds) return "a zone does not change what it says";
        s = {};
        e = look(z, { -8, 0, 0 }, 12, 0.1f, false, s);  // 2 of 4 m inside
        if (!near1(e.exposureEV, 0.5f) || !near1(e.cloudCoverage, 0.55f) || !near1(s.sunIntensity, 0.75f)) return std::format("half inside of a zone is not half of it: {}", e.exposureEV);
        s = {};
        e = look(z, { 4, 0, 0 }, 12, 0.1f, false, s);
        if (!near1(e.exposureEV, 2) || !near1(e.gradeSaturation, 0.25f) || !near1(s.sunTint.y, 0) || z.active() != 2) return "zones in each other are not applied one after the other";
        s = {};
        if (e = look(z, { 100, 0, 0 }, 12, 0.1f, false, s); e.exposureEV != 0.0f) return "a zone counts at any hour";
        if (e = look(z, { 100, 0, 0 }, 20, 0.1f, false, s); !near1(e.exposureEV, 3)) return "a zone does not count at its hour";
        if (e = look(z, { 200, 0, 0 }, 20, 0.1f, false, s); e.exposureEV != 0.0f) return "a zone does not wait for the story";
        scene.registry().each<LookZoneComponent>([](ecs::EntityId, LookZoneComponent& c) { c.holds = true; c.seconds = 2.0f; });
        if (e = look(z, { 200, 0, 0 }, 20, 0.5f, false, s); !near1(e.exposureEV, 3.0f * 0.15625f)) return std::format("a zone does not take its time to come: {}", e.exposureEV);  // a quarter of the way, smoothed
        if (e = look(z, { 200, 0, 0 }, 20, 0.5f, true, s); !near1(e.exposureEV, 3)) return "after a cut a zone is not there at once";
        if (e = look(z, { -50, 0, 0 }, 20, 1.0f, false, s); !near1(e.exposureEV, 1.5f)) return "a zone does not take its time to go";
        if (e = look(z, { -50, 0, 0 }, 20, 1.5f, false, s); e.exposureEV != 0.0f || z.active() != 0) return "a zone stays";
        // ---- what 200 zones cost a view that stands in two of them ----
        {
            Scene many;
            for (u32 i = 0; i < 200; ++i)
            {
                const ecs::EntityId at = many.createEntity("Many");
                many.transform(at).position = { i < 2 ? 0.0 : 100.0 * i, 0, 0 };
                auto& q = many.registry().emplace<LookZoneComponent>(at);
                q.size = { 20, 10, 20 };
                q.changes = { "exposure + 1", "gradeSaturation = 0.5", "cloudCoverage = 0.9", "sunIntensity * 0.5", "clouds = false" };
            }
            many.updateTransforms();
            LookZones view;
            EnvironmentComponent env;
            const auto t0 = std::chrono::steady_clock::now();
            for (u32 i = 0; i < 200; ++i) { env = {}; view.update(many, {}, 12, 0.016f, false); view.apply(env, s, false); view.apply(env, s, true); }
            ACH_LOG_INFO("SelfTest", "T26.2: 200 look zones, two of them active: {:.1f} us per view", std::chrono::duration<f64, std::micro>(std::chrono::steady_clock::now() - t0).count() / 200.0);
        }
        scene.destroyEntity(scene.findByName("Wide"));
        if (e = look(z, { -5, 0, 0 }, 12, 0.1f, true, s); z.active() != 0) return "a deleted zone goes on";
        return {};
    }
}
