#pragma once

#include <Acheron/Render/WorldRenderer.h>
#include <array>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace acheron::render
{
    // T15.3: five steps between "runs anywhere" and "offline quality". Every row of the table in QualityPresets.cpp is one
    // setting with its five values; a new feature with a price adds its row there. High is the engine's default look at 67 %
    // render scale, so a setting that isn't in the table keeps what it had.
    enum class QualityPreset : u32
    {
        Low,
        Medium,
        High,
        Ultra,
        Cinematic,
    };
    inline constexpr u32 kQualityPresets = 5;
    inline constexpr std::array<const char*, kQualityPresets> kQualityPresetNames{ "Low", "Medium", "High", "Ultra", "Cinematic" };

    void applyQualityPreset(RenderSettings& settings, QualityPreset preset);

    // The preset all settings of the table agree with; none = custom. The render scale doesn't count while dynamic
    // resolution moves it.
    [[nodiscard]] std::optional<QualityPreset> activeQualityPreset(const RenderSettings& settings);

    [[nodiscard]] std::optional<QualityPreset> parseQualityPreset(std::string_view name);  // case ignored

    // The table as text, one row per setting ("name | low | medium | ...").
    [[nodiscard]] std::string describeQualityPresets();

    [[nodiscard]] std::string checkQualityPresets();  // self-test, empty = passed
}
