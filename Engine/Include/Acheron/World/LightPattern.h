#pragma once
// T26.8: what a light throws, and how it lives: measured profiles (IES LM-63 files), and brightness over time.
#include <Acheron/Math/Math.h>
#include <Acheron/Core/Types.h>
#include <string>
#include <string_view>
#include <vector>

namespace acheron::content { class AssetDatabase; }

namespace acheron::world
{
    struct LightComponent;

    inline constexpr std::string_view kLightProfileExtension = ".ies";
    inline constexpr std::string_view kLightFolder = "Content/Lights/";

    // A lamp as it was measured: how bright it is in every direction, from the way it points.
    struct LightProfile
    {
        static constexpr u32 kAround = 64, kAway = 256;  // texels: around the axis, away from it (finer near it, see profileRow)
        f32 candela{ 0.0f };      // the brightest direction
        f32 lumens{ 0.0f };       // all of it together
        std::vector<f32> values;  // kAround * kAway, 1 = the brightest
        [[nodiscard]] f32 at(f32 away, f32 around) const;  // rad
    };
    [[nodiscard]] bool isLightProfile(std::string_view path);
    [[nodiscard]] bool readLightProfile(std::string_view text, LightProfile& out, std::string& error);

    // As a texture asset; 0 = there is no such file, or it cannot be read.
    u64 loadLightProfile(content::AssetDatabase& assets, const std::string& path);
    u64 addLightProfile(content::AssetDatabase& assets, const std::string& path, std::string_view text);
    [[nodiscard]] std::string lightProfileText(const content::AssetDatabase& assets, const std::string& path);
    // Profiles and pictures in Content/Lights, so that they can be chosen.
    u32 scanLights(content::AssetDatabase& assets);

    // What the light is times now, 1 = as set. Nothing is remembered: the same light at the same moment is the same everywhere.
    [[nodiscard]] f32 lightLife(const LightComponent& l, f64 seconds, u64 key);
    // Where the flame is, m from its place.
    [[nodiscard]] Vec3 lightSway(const LightComponent& l, f64 seconds, u64 key);

    [[nodiscard]] std::string checkLightPatterns(content::AssetDatabase& assets);  // T26.8 self-test, "" = right
}
