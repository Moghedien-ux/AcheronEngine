// T26.1: see WeatherKind.h
#include <Acheron/World/WeatherKind.h>
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Core/JsonWriter.h>
#include <Acheron/Core/Logger.h>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <numeric>

namespace acheron::world
{
    using reflect::AssetKind;

    const reflect::TypeInfo& weatherKindType()
    {
        static const reflect::TypeInfo* t = [] {
            reflect::TypeBuilder<WeatherKind> b("WeatherKind", "Weather");
            b.field("clouds", &WeatherKind::clouds, "Clouds").range(0.0f, 1.0f).speed(0.005f).tooltip("Share of the sky below clouds: 0 clear, 1 closed.")
            .field("cloudType", &WeatherKind::cloudType, "Cloud Shape").range(0.0f, 1.0f).speed(0.005f).tooltip("0 flat layers, 0.5 heaps, 1 towers.")
            .field("cloudDensity", &WeatherKind::cloudDensity, "Cloud Density").range(0.0f, 0.3f).speed(0.0005f)
            .field("cirrus", &WeatherKind::cirrus, "High Thin Clouds").range(0.0f, 1.0f).speed(0.005f)
            .field("sun", &WeatherKind::sun, "Sunlight").range(0.0f, 2.0f).speed(0.005f).tooltip("Share of the sun's light that comes through.")
            .field("sunTint", &WeatherKind::sunTint, "Sun Tint").color()
            .field("greyLight", &WeatherKind::greyLight, "Gray Light").range(0.0f, 1.0f).speed(0.01f).tooltip("How much of their own color the sun and the sky lose below the clouds. 1: an evening is as gray as noon, in the color of Sun Tint.")
            .field("brightness", &WeatherKind::brightness, "Brightness (EV)").range(-4.0f, 4.0f).speed(0.01f).tooltip("Of the whole picture. The camera gets used to less light; below 0 a storm stays dark all the same.")
            .field("fog", &WeatherKind::fog, "Fog").range(0.0f, 0.5f).speed(0.0002f).tooltip("Extinction per metre at the ground: 0.002 clear, 0.02 mist, 0.1 thick.")
            .field("fogHeight", &WeatherKind::fogHeight, "Fog Height (m)").range(0.0f, 500.0f).speed(0.1f).tooltip("So many metres higher it is half as thick. 0 = as the Environment says.")
            .field("fogNoise", &WeatherKind::fogNoise, "Fog Unevenness").range(0.0f, 1.0f).speed(0.005f)
            .field("fogColor", &WeatherKind::fogColor, "Fog Color").color()
            .field("wind", &WeatherKind::wind, "Wind (m/s)").range(0.0f, 36.0f).speed(0.05f)
            .field("rain", &WeatherKind::rain, "Rain").range(0.0f, 1.0f).speed(0.005f)
            .field("flakes", &WeatherKind::flakes, "Flakes").range(0.0f, 1.0f).speed(0.005f).tooltip("Snow, ash, dust, embers in the air. None below roofs.")
            .field("flakeColor", &WeatherKind::flakeColor, "Flake Color").color()
            .field("flakeSize", &WeatherKind::flakeSize, "Flake Size (mm)").range(0.5f, 60.0f).speed(0.05f)
            .field("flakeFall", &WeatherKind::flakeFall, "Falls With (m/s)").range(-4.0f, 12.0f).speed(0.01f).tooltip("Below 0 they rise.")
            .field("flakeDrift", &WeatherKind::flakeDrift, "Goes With the Wind").range(0.0f, 1.0f).speed(0.005f)
            .field("flakeGlow", &WeatherKind::flakeGlow, "Flake Glow").range(0.0f, 50.0f).speed(0.02f).tooltip("Light of their own, for embers.")
            .field("snowCover", &WeatherKind::snowCover, "Snow on the Ground").range(0.0f, 1.0f).speed(0.005f).tooltip("On everything that looks up and lies open; a Large Terrain with a snow depth gets prints in it.")
            .field("dustCover", &WeatherKind::dustCover, "Dust on Things").range(0.0f, 1.0f).speed(0.005f).tooltip("Also ash, sand, pollen: see its color.")
            .field("dustColor", &WeatherKind::dustColor, "Dust Color").color()
            .field("coverMinutes", &WeatherKind::coverMinutes, "Covered After (min)").range(0.02f, 240.0f).speed(0.02f).tooltip("From bare to covered. As long until it is gone, when this kind has less than the one before.")
            .field("lightning", &WeatherKind::lightning, "Lightning (per min)").range(0.0f, 60.0f).speed(0.02f)
            .field("lightningNearest", &WeatherKind::lightningNearest, "Strikes From (m)").range(100.0f, 20000.0f).speed(5.0f)
            .field("lightningFarthest", &WeatherKind::lightningFarthest, "Strikes To (m)").range(100.0f, 20000.0f).speed(5.0f)
            .field("lightningBolts", &WeatherKind::lightningBolts, "To the Ground").range(0.0f, 1.0f).speed(0.005f).tooltip("Share of the strikes with a bolt; the others light up the clouds from within.")
            .field("lightningColor", &WeatherKind::lightningColor, "Lightning Color").color()
            .field("aurora", &WeatherKind::aurora, "Northern Lights").range(0.0f, 4.0f).speed(0.01f).tooltip("At night, where no clouds are in front.")
            .field("auroraColor", &WeatherKind::auroraColor, "Their Color Below").color()
            .field("auroraTop", &WeatherKind::auroraTop, "Their Color Above").color()
            .field("sound", &WeatherKind::sound, "Sound").asset(AssetKind::Sound).tooltip("A looping sound, on top of rain and wind, which are there by themselves.")
            .field("soundVolume", &WeatherKind::soundVolume, "Sound Volume").range(0.0f, 2.0f).speed(0.01f)
            .field("thunder", &WeatherKind::thunder, "Thunder").asset(AssetKind::Sound).tooltip("Empty: the one built in. It comes after the light, by the distance.");
            return &b.type();
        }();
        return *t;
    }

    std::string writeWeather(const WeatherKind& k, const reflect::AssetResolver* assets)
    {
        JsonValue::Object o;
        o["format"]  = "AcheronWeather";
        o["version"] = 1;
        o["data"]    = reflect::toJson(weatherKindType(), &k, assets);
        return json::write(JsonValue(std::move(o)), true);
    }

    std::optional<WeatherKind> readWeather(const std::string& text, const reflect::AssetResolver* assets, std::string& error)
    {
        const Result<JsonValue> json = JsonValue::parse(text);
        if (!json) { error = "this is no JSON"; return std::nullopt; }
        if ((*json)["format"].asString() != "AcheronWeather") { error = "this is no weather"; return std::nullopt; }
        if ((*json)["version"].asInt(0) > 1) { error = "a newer engine wrote this"; return std::nullopt; }
        WeatherKind k;
        reflect::fromJson(weatherKindType(), &k, (*json)["data"], assets);
        k.lightningFarthest = (std::max)(k.lightningFarthest, k.lightningNearest);
        return k;
    }

    bool updateWeatherAsset(content::AssetDatabase& assets, u64 id, const std::string& json, std::string& error)
    {
        content::WeatherAsset* a = assets.weather(id);
        if (!a) { error = "there is no such weather"; return false; }
        std::optional<WeatherKind> k = readWeather(json, &assets.resolver(), error);
        if (!k) return false;
        a->json = json;
        a->kind = std::make_shared<const WeatherKind>(std::move(*k));
        ++a->revision;
        return true;
    }

    void setWeatherKind(content::AssetDatabase& assets, u64 id, const WeatherKind& k)
    {
        content::WeatherAsset* a = assets.weather(id);
        if (!a) return;
        a->kind = std::make_shared<const WeatherKind>(k);
        a->json = writeWeather(k, &assets.resolver());
        ++a->revision;
    }

    u64 loadWeatherFile(content::AssetDatabase& assets, const std::string& path)
    {
        std::error_code ec;
        std::string file = path;
        if (!std::filesystem::exists(file, ec)) file = assets.contentRoot() + path;
        std::ifstream f(file, std::ios::binary);
        if (!f) return 0;
        const std::string text{ std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>() };
        const u64 id = assets.addWeather(path, {});
        std::string error;
        if (!updateWeatherAsset(assets, id, text, error)) ACH_LOG_WARN("Weather", "'{}': {}", path, error);
        return id;
    }

    u32 scanWeather(content::AssetDatabase& assets)
    {
        namespace fs = std::filesystem;
        std::error_code ec;
        std::vector<std::string> files;
        for (auto it = fs::recursive_directory_iterator(assets.contentRoot() + std::string(kWeatherFolder), ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
            if (std::string f = it->path().generic_string().substr(assets.contentRoot().size()); f.ends_with(kWeatherExtension)) files.push_back(std::move(f));
        std::ranges::sort(files);
        u32 n = 0;
        for (const std::string& f : files) n += loadWeatherFile(assets, f) != 0;
        return n;
    }

    u64 findWeather(content::AssetDatabase& assets, std::string_view name)
    {
        if (name.empty()) return 0;
        const auto plain = [](std::string_view s) {  // "Northern Lights" = "northern-lights"
            std::string out;
            for (const char c : s) if (c != ' ' && c != '-' && c != '_') out += static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c);
            return out;
        };
        const std::string wanted = plain(name);
        for (const u64 id : assets.weathers())
            if (const content::WeatherAsset* a = assets.weather(id); a && (a->path == name || plain(a->name) == wanted)) return id;
        const std::string path = name.ends_with(kWeatherExtension) ? std::string(name) : std::string(kWeatherFolder) + std::string(name) + std::string(kWeatherExtension);
        return loadWeatherFile(assets, path);
    }

    namespace
    {
        u32 next(u32& s) noexcept
        {
            s = s * 747796405u + 2891336453u;
            const u32 w = ((s >> ((s >> 28u) + 4u)) ^ s) * 277803737u;
            return (w >> 22u) ^ w;
        }
        f32 chance(u32& s) noexcept { return static_cast<f32>(next(s) >> 8) * (1.0f / 16777216.0f); }
        f32 between(u32& s, f32 a, f32 b) noexcept { return a + (b - a) * chance(s); }
    }

    usize weatherOfCycle(usize count, f64 seconds, f32 minutesEach)
    {
        if (count < 2) return 0;
        const u64 slot = static_cast<u64>((std::max)(seconds, 0.0) / (static_cast<f64>((std::max)(minutesEach, 0.01f)) * 60.0));
        if (count == 2) return slot % 2;
        const auto round = [&](u64 r) {
            std::vector<usize> order(count);
            std::iota(order.begin(), order.end(), usize{ 0 });
            u32 s = static_cast<u32>(r * 2654435761u + 977u);
            for (usize i = count - 1; i > 0; --i) std::swap(order[i], order[next(s) % (i + 1)]);
            return order;
        };
        const u64 r = slot / count;
        std::vector<usize> now = round(r);
        if (r > 0 && now.front() == round(r - 1).back()) std::swap(now[0], now[1]);  // where two rounds meet
        return now[slot % count];
    }

    f32 WeatherStrike::light() const noexcept
    {
        f32 sum = 0.0f;
        for (u32 i = 0; i < strokes; ++i)
            if (age >= at[i]) sum += power[i] * std::exp((at[i] - age) / 0.055f);
        return sum;
    }

    bool WeatherStrike::dark() const noexcept { return age > at[strokes - 1] + 0.40f; }

    void stepStrikes(std::vector<WeatherStrike>& strikes, const LightningSetup& s, const DVec3& camera, f32 dt, u32& random)
    {
        for (WeatherStrike& k : strikes)
        {
            k.age += dt;
            if (k.distance <= 0.0f) k.distance = (std::max)(static_cast<f32>((k.foot - camera).length()), 1.0f);  // a script made it
        }
        // Without a sound device nobody hears it: then it goes when it would have been heard.
        std::erase_if(strikes, [](const WeatherStrike& k) { return k.dark() && (k.heard || k.age > k.distance / kThunderSpeed + 1.0f); });
        if (s.perMinute <= 0.0f || dt <= 0.0f || strikes.size() >= 32) return;
        if (chance(random) >= s.perMinute / 60.0f * dt) return;
        WeatherStrike k;
        k.seed     = next(random) | 1u;
        const f32 way = between(random, 0.0f, 2.0f * kPi);
        k.distance = between(random, s.nearest, (std::max)(s.farthest, s.nearest));
        k.foot     = camera + DVec3{ std::cos(way) * k.distance, 0.0, std::sin(way) * k.distance };
        k.top      = (std::max)(s.cloudBase, 200.0f) * between(random, 1.0f, 1.15f);
        k.bolt     = chance(random) < s.bolts;
        k.strokes  = 1u + next(random) % 4u;
        f32 t = 0.0f;
        for (u32 i = 0; i < k.strokes; ++i)
        {
            k.at[i]    = t;
            k.power[i] = i == 0 ? 1.0f : between(random, 0.35f, 0.95f);
            t += between(random, 0.05f, 0.16f);
        }
        strikes.push_back(k);
    }

    namespace
    {
        void split(std::vector<Vec3>& p, f32 rough, u32& s)
        {
            std::vector<Vec3> out;
            out.reserve(p.size() * 2);
            for (usize i = 0; i + 1 < p.size(); ++i)
            {
                const Vec3 a = p[i], b = p[i + 1], way = b - a;
                const f32 length = way.length();
                Vec3 side = Vec3::cross(way, { chance(s) - 0.5f, chance(s) - 0.5f, chance(s) - 0.5f });
                side = side.lengthSq() > 1e-6f ? side.normalized() : Vec3{ 1, 0, 0 };
                out.push_back(a);
                out.push_back((a + b) * 0.5f + side * (length * between(s, -rough, rough)));
            }
            out.push_back(p.back());
            p = std::move(out);
        }
    }

    void makeBolt(const WeatherStrike& k, const DVec3& origin, std::vector<BoltPiece>& out)
    {
        u32 s = k.seed;
        const Vec3 foot = (k.foot - origin).toFloat() - Vec3{ 0, 120.0f, 0 };  // the ground may lie lower than the camera did
        const Vec3 top  = foot + Vec3{ between(s, -0.18f, 0.18f) * k.top, k.top + 120.0f, between(s, -0.18f, 0.18f) * k.top };
        const auto line = [&out](const std::vector<Vec3>& p, f32 from, f32 to) {
            const f32 n = static_cast<f32>((std::max<usize>)(p.size() - 1, 1));
            for (usize i = 0; i + 1 < p.size(); ++i)
                out.push_back({ p[i], from + (to - from) * static_cast<f32>(i) / n, p[i + 1], from + (to - from) * static_cast<f32>(i + 1) / n });
        };
        std::vector<Vec3> main{ top, foot };
        for (u32 i = 0; i < 6; ++i) split(main, i < 2 ? 0.16f : 0.13f, s);
        line(main, 1.0f, 0.8f);
        // Branches leave downwards, get thinner and end in the air.
        const auto branch = [&](auto&& self, const Vec3& from, const Vec3& way, f32 length, f32 width, u32 depth) -> void {
            const Vec3 aside{ between(s, -1.0f, 1.0f), between(s, -0.5f, 0.1f), between(s, -1.0f, 1.0f) };
            const Vec3 to = from + (way + aside * 0.9f).normalized() * length;
            std::vector<Vec3> p{ from, to };
            for (u32 i = 0; i < 4; ++i) split(p, 0.15f, s);
            line(p, width, width * 0.15f);
            if (depth > 0 && chance(s) < 0.7f) self(self, p[p.size() / 2], (to - from).normalized(), length * 0.5f, width * 0.5f, depth - 1);
        };
        const u32 branches = 3u + next(s) % 5u;
        for (u32 i = 0; i < branches; ++i)
        {
            const usize at = main.size() / 12 + next(s) % (main.size() * 3 / 5);
            branch(branch, main[at], (main[at + 1] - main[at]).normalized(), k.top * between(s, 0.12f, 0.38f), 0.45f, 1);
        }
    }

    std::optional<f32> WeatherNow::number(std::string_view name) const noexcept
    {
        const std::pair<std::string_view, f32> all[] = {
            { "rain", rain }, { "flakes", flakes }, { "wind", wind }, { "fog", fog }, { "clouds", clouds }, { "wetness", wetness },
            { "snowCover", snowCover }, { "dustCover", dustCover }, { "aurora", aurora }, { "share", share }
        };
        for (const auto& [n, v] : all) if (n == name) return v;
        return std::nullopt;
    }
}
