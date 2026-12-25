// T26.1: self-test of weather made in data: files, going from kind to kind, a cycle, strikes, covers.
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Core/JsonWriter.h>
#include <Acheron/Render/WeatherSystem.h>
#include <algorithm>
#include <cmath>
#include <format>

namespace acheron::render
{
    std::string checkWeatherKinds(content::AssetDatabase& assets)
    {
        using namespace world;
        std::string error;
        // A file keeps every value.
        WeatherKind k;
        k.clouds = 0.77f; k.fogHeight = 33.0f; k.flakes = 0.5f; k.flakeColor = { 0.1f, 0.2f, 0.3f }; k.dustCover = 0.6f; k.lightning = 7.0f; k.aurora = 1.5f; k.coverMinutes = 0.5f; k.wind = 17.0f; k.snowCover = 1.0f;
        const std::optional<WeatherKind> again = readWeather(writeWeather(k, &assets.resolver()), &assets.resolver(), error);
        if (!again) return "a file that was just written can not be read: " + error;
        for (const reflect::FieldInfo& f : weatherKindType().fields)
            if (json::write(reflect::toJson(weatherKindType(), &k, &assets.resolver())[f.name], false) != json::write(reflect::toJson(weatherKindType(), &*again, &assets.resolver())[f.name], false)) return "the file loses " + f.name;
        if (readWeather("{\"format\":\"AcheronSound\"}", nullptr, error)) return "another file is taken for weather";

        // From one kind to another: no jump, and it arrives.
        EnvironmentComponent env{};
        env.weatherEnabled = true;
        env.weatherTransitionSeconds = 4.0f;
        WeatherKind calm;
        calm.clouds = 0.1f; calm.wind = 2.0f; calm.flakes = 0.0f; calm.snowCover = 0.0f; calm.coverMinutes = 0.1f;
        const auto run = [&](WeatherBlender& b, const WeatherGoal& g, f32 seconds, f32& jump) {
            constexpr f32 kStep = 1.0f / 60.0f;
            WeatherValues before = b.current(), v = before;
            for (f32 t = 0.0f; t < seconds; t += kStep)
            {
                v = b.step(env, true, -1, false, kStep, false, false, g);
                if (before.active) jump = (std::max)({ jump, std::abs(v.cloudCoverage - before.cloudCoverage), std::abs(v.windSpeed - before.windSpeed) / 36.0f, std::abs(v.flakes - before.flakes),
                                                       std::abs(v.snowCover - before.snowCover), std::abs(v.sunIntensityScale - before.sunIntensityScale) });
                before = v;
            }
            return v; };
        WeatherBlender b;
        f32 jump = 0.0f;
        WeatherValues v = run(b, { &calm, 11 }, 0.2f, jump);
        if (std::abs(v.cloudCoverage - 0.1f) > 1e-3f || !v.own) return "a kind does not count from the start";
        jump = 0.0f;
        v = run(b, { &k, 12 }, 2.0f, jump);
        if (v.cloudCoverage < 0.2f || v.cloudCoverage > 0.7f || v.share < 0.4f || v.share > 0.6f) return std::format("half way it should be in between: {} at {}", v.cloudCoverage, v.share);
        if (std::abs(v.flakeColor.x - k.flakeColor.x) > 0.02f) return "flakes have the colour of a kind that has none";
        v = run(b, { &calm, 11 }, 1.0f, jump);  // turned round on the way
        v = run(b, { &k, 12 }, 40.0f, jump);
        if (jump > 0.03f) return std::format("it jumps by {}", jump);
        if (std::abs(v.cloudCoverage - 0.77f) > 1e-3f || v.share < 1.0f) return "it does not arrive";
        if (std::abs(v.snowCover - 1.0f) > 1e-3f) return std::format("the ground is not covered: {}", v.snowCover);
        v = run(b, { &calm, 11 }, 5.0f, jump);
        if (v.wetness < 0.05f) return std::format("melting snow leaves nothing wet: {}", v.wetness);
        v = run(b, { &calm, 11 }, 6.0f, jump);
        if (v.snowCover > 1e-3f) return std::format("snow does not go: {}", v.snowCover);

        // Back to one of the states, which must be what it is without any kind.
        env.weatherState = WeatherState::Overcast;
        v = run(b, {}, 6.0f, jump);
        WeatherBlender plain;
        f32 none = 0.0f;
        const WeatherValues p = run(plain, {}, 0.1f, none);
        if (std::abs(v.cloudCoverage - p.cloudCoverage) > 1e-3f || std::abs(v.windSpeed - p.windSpeed) > 1e-2f || v.own != p.own) return "after a kind a state is not what it was";
        if (jump > 0.03f) return std::format("it jumps by {} on the way back", jump);
        // In the editor it is there at once.
        v = b.step(env, true, -1, false, 1.0f / 60.0f, false, false, { &k, 12, true });
        if (std::abs(v.snowCover - 1.0f) > 1e-3f || std::abs(v.cloudCoverage - 0.77f) > 1e-3f) return "it is not there at once while nothing is played";

        // A cycle: every kind once in a round, never the same twice in a row.
        std::vector<u32> times(5);
        usize last = 99;
        for (u32 i = 0; i < 500; ++i)
        {
            const usize now = weatherOfCycle(5, (static_cast<f64>(i) + 0.5) * 60.0, 1.0f);
            if (now >= 5 || now == last) return "a cycle shows the same weather twice in a row";
            last = now;
            ++times[now];
        }
        for (const u32 n : times) if (n != 100) return std::format("a cycle is not fair: {} of 100", n);

        // Strikes: as many as asked for, where they are asked for, and each is over after its thunder.
        std::vector<WeatherStrike> strikes;
        u32 random = 5, count = 0;
        usize most = 0;
        f32 brightest = 0.0f;
        std::vector<u32> seen;
        for (u32 i = 0; i < 60 * 60 * 20; ++i)
        {
            stepStrikes(strikes, { 12.0f, 500.0f, 3000.0f, 0.5f, 1400.0f }, { 10.0, 20.0, 30.0 }, 1.0f / 60.0f, random);
            for (WeatherStrike& s : strikes)
            {
                if (std::ranges::find(seen, s.seed) == seen.end())
                {
                    seen.push_back(s.seed);
                    ++count;
                    if (s.distance < 499.0f || s.distance > 3001.0f || std::abs(s.foot.y - 20.0) > 0.01) return "a strike is where it should not be";
                }
                brightest = (std::max)(brightest, s.light());
                if (s.age > s.distance / kThunderSpeed) s.heard = true;
            }
            most = (std::max)(most, strikes.size());
        }
        if (count < 180 || count > 300) return std::format("{} strikes in 20 minutes instead of about 240", count);
        if (brightest < 0.9f || most > 16) return std::format("strikes: {} at once, brightest {}", most, brightest);
        std::vector<BoltPiece> one, two;
        WeatherStrike s;
        s.seed = 77;
        makeBolt(s, {}, one);
        makeBolt(s, {}, two);
        if (one.size() < 80 || one.size() > 1200 || one.size() != two.size() || (one[40].a - two[40].a).length() > 0.0f) return std::format("a bolt has {} pieces", one.size());
        if (std::abs(one.front().a.y - s.top) > 1.0f) return "a bolt does not begin in the clouds";

        // Those that come with the engine.
        const u32 there = scanWeather(assets);
        for (const u64 id : assets.weathers())
            if (const content::WeatherAsset* a = assets.weather(id); !a->kind) return "can not be read: " + a->path;
        if (there > 0 && findWeather(assets, "blizzard") == 0) return "Blizzard is not found by its name";
        return {};
    }
}
