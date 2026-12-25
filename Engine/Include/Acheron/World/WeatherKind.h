#pragma once
// =====================================================================================
// T26.1 — Weather made in data.
//
// A kind (.achweather) says what the sky, the air, rain and falling flakes, the ground, lightning, northern lights and the
// sound are like. The Environment names one and goes over to it within its transition time; scripts can name others, and a
// Weather Cycle lets several follow one another. Without a kind the five states of T7.7 stay what they were.
//
// WeatherNow is what the weather is like in this moment. The renderer writes it, sounds, scripts and the game read it.
// =====================================================================================
#include <Acheron/Math/Math.h>
#include <Acheron/Reflect/Reflect.h>
#include <array>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace acheron::content { class AssetDatabase; }

namespace acheron::world
{
    inline constexpr std::string_view kWeatherExtension = ".achweather";
    inline constexpr std::string_view kWeatherFolder    = "Content/Weather/";

    struct WeatherKind
    {
        // sky
        f32  clouds{ 0.45f }, cloudType{ 0.5f }, cloudDensity{ 0.03f }, cirrus{ 0.4f };  // as in the Environment
        f32  sun{ 1.0f };                                // share of the sunlight that comes through
        Vec3 sunTint{ 1.0f, 1.0f, 1.0f };
        f32  greyLight{ 0.0f };                          // how much of its colour the light of sun and sky loses below the clouds
        f32  brightness{ 0.0f };                         // EV, of the whole picture: eyes make up for less light, a storm should stay dark
        // air
        f32  fog{ 0.0035f };                             // extinction (1/m) at the ground
        f32  fogHeight{ 0.0f };                          // m over which it gets half as thick; 0 = as in the Environment
        f32  fogNoise{ 0.45f };
        Vec3 fogColor{ 0.90f, 0.92f, 0.95f };
        f32  wind{ 8.0f };                               // m/s
        // what falls
        f32  rain{ 0.0f };
        f32  flakes{ 0.0f };                             // snow, ash, dust: 0 none .. 1 as many as the quality allows
        Vec3 flakeColor{ 0.95f, 0.97f, 1.0f };
        f32  flakeSize{ 7.0f };                          // mm
        f32  flakeFall{ 1.3f };                          // m/s
        f32  flakeDrift{ 0.6f };                         // share of the wind that takes them along
        f32  flakeGlow{ 0.0f };                          // light of their own: embers
        // ground
        f32  snowCover{ 0.0f }, dustCover{ 0.0f };       // where it goes to in time
        Vec3 dustColor{ 0.42f, 0.36f, 0.28f };
        f32  coverMinutes{ 4.0f };                       // from bare to covered, and back when this kind has less
        // lightning
        f32  lightning{ 0.0f };                          // strikes a minute
        f32  lightningNearest{ 700.0f }, lightningFarthest{ 5000.0f };  // m from the camera
        f32  lightningBolts{ 0.5f };                     // share that goes to the ground; the others stay in the clouds
        Vec3 lightningColor{ 0.76f, 0.85f, 1.0f };
        // northern lights
        f32  aurora{ 0.0f };
        Vec3 auroraColor{ 0.16f, 1.0f, 0.48f }, auroraTop{ 0.62f, 0.18f, 0.85f };
        // sound
        reflect::AssetRef sound;                         // a loop of its own, on top of rain and wind
        f32  soundVolume{ 0.8f };
        reflect::AssetRef thunder;                       // empty = the thunder built in
    };

    [[nodiscard]] const reflect::TypeInfo& weatherKindType();
    [[nodiscard]] std::string writeWeather(const WeatherKind& k, const reflect::AssetResolver* assets);
    [[nodiscard]] std::optional<WeatherKind> readWeather(const std::string& text, const reflect::AssetResolver* assets, std::string& error);

    // Replaces what an asset holds; false: it stays as it was.
    bool updateWeatherAsset(content::AssetDatabase& assets, u64 id, const std::string& json, std::string& error);
    void setWeatherKind(content::AssetDatabase& assets, u64 id, const WeatherKind& k);
    u64 loadWeatherFile(content::AssetDatabase& assets, const std::string& path);                  // 0: there is none
    u32 scanWeather(content::AssetDatabase& assets);                                               // Content/Weather
    [[nodiscard]] u64 findWeather(content::AssetDatabase& assets, std::string_view name);          // "Blizzard", "northern-lights", or its path; 0: there is none

    // Which one of a cycle's kinds it is after so many seconds. Rounds in which each comes once, in an order of its own each time,
    // never the same twice in a row. The same time gives the same answer on every computer.
    [[nodiscard]] usize weatherOfCycle(usize count, f64 seconds, f32 minutesEach);

    // ---- lightning ----------------------------------------------------------------------------------------------------
    struct WeatherStrike
    {
        DVec3 foot{};              // below it, at the height of the camera when it struck
        f32   top{ 1500.0f };      // m above the foot
        f32   distance{ 0.0f };    // m from the camera; 0: not measured yet
        f32   age{ 0.0f };         // s
        std::array<f32, 4> at{}, power{};  // its strokes: when (s) and how bright
        u32   strokes{ 1 }, seed{ 1 };
        bool  bolt{ false };       // to the ground; the others stay in the clouds
        bool  heard{ false };

        [[nodiscard]] f32 light() const noexcept;  // now: 0 .. about 1
        [[nodiscard]] bool dark() const noexcept;  // it gives no light any more
    };

    inline constexpr f32 kThunderSpeed = 343.0f;  // m/s

    struct LightningSetup { f32 perMinute{ 0.0f }, nearest{ 700.0f }, farthest{ 5000.0f }, bolts{ 0.5f }, cloudBase{ 1500.0f }; };
    // Lets time pass: old strikes go, new ones come by chance.
    void stepStrikes(std::vector<WeatherStrike>& strikes, const LightningSetup& s, const DVec3& camera, f32 dt, u32& random);

    struct BoltPiece { Vec3 a; f32 wa; Vec3 b; f32 wb; };  // from a to b, half as wide as wa and wb (m)
    // Its way through the air, relative to `origin`: the same for the same strike.
    void makeBolt(const WeatherStrike& s, const DVec3& origin, std::vector<BoltPiece>& out);

    // ---- now ------------------------------------------------------------------------------------------------------------
    struct WeatherNow
    {
        bool active{ false };
        u64  kind{ 0 };            // the kind it is, or goes to; 0 = one of the five states
        i32  state{ 0 };           // that state
        f32  share{ 1.0f };        // how far it has got
        f32  rain{ 0.0f }, flakes{ 0.0f }, wind{ 0.0f }, fog{ 0.0f }, clouds{ 0.0f }, wetness{ 0.0f }, snowCover{ 0.0f }, dustCover{ 0.0f }, aurora{ 0.0f };
        f32  volume{ 0.0f };       // of rain, wind and thunder
        struct Loop { u64 sound{ 0 }; f32 volume{ 0.0f }; };
        std::array<Loop, 2> loops{};  // of the kind before and this one
        u64  thunder{ 0 };         // 0 = the one built in
        std::vector<WeatherStrike> strikes;
        u32  random{ 0x51ed270bu };

        // "rain", "flakes", "wind", ...; nullopt: there is no such number
        [[nodiscard]] std::optional<f32> number(std::string_view name) const noexcept;
    };
}
