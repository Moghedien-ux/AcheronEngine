#include <Acheron/Render/QualityPresets.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <format>
#include <variant>

namespace acheron::render
{
    namespace
    {
        template <typename T>
        struct Row
        {
            T RenderSettings::* field;
            std::array<T, kQualityPresets> values;
        };
        struct Setting
        {
            const char* name;
            std::variant<Row<bool>, Row<u32>, Row<f32>> row;
        };
        using S = RenderSettings;

        const Setting kTable[] = {
            // Shadows of local lights are on everywhere: without them fires shine through walls and the scene looks different, not cheaper.
            // Height maps too: they also decide how the layers of a terrain blend, so the ground would change its colour.
            //                                                                 Low     Medium  High    Ultra   Cinematic
            { "Render scale",                 Row<f32>{ &S::renderScale,          { 0.50f,  0.58f,  0.67f,  0.77f,  1.00f } } },
            { "Sharpening",                   Row<f32>{ &S::sharpen,              { 0.35f,  0.30f,  0.25f,  0.25f,  0.20f } } },
            { "Adaptive shading",             Row<bool>{ &S::adaptiveShading,     { true,   true,   true,   true,   false } } },
            { "Adaptive shading, contrast",   Row<f32>{ &S::adaptiveShadingContrast, { 0.20f, 0.15f,  0.10f,  0.07f,  0.10f } } },
            { "Fast foliage GI",             Row<bool>{ &S::fastFoliageGi,       { true,   true,   true,   true,   false } } },
            { "Mesh error (px)",              Row<f32>{ &S::lodErrorPixels,       { 2.00f,  1.40f,  1.00f,  0.75f,  0.50f } } },
            { "Cluster error (px)",           Row<f32>{ &S::clusterLodPixels,     { 2.00f,  1.40f,  1.00f,  0.75f,  0.50f } } },
            { "Plant error (x)",              Row<f32>{ &S::foliageLodScale,      { 12.00f, 10.00f, 8.00f,  5.00f,  2.00f } } },
            { "Cluster pool (MiB)",           Row<u32>{ &S::clusterPoolMB,        { 128u,   256u,   512u,   768u,   1024u } } },
            { "Grass density",                Row<f32>{ &S::grassDensity,         { 0.40f,  0.70f,  1.00f,  1.00f,  1.00f } } },
            { "Grass distance",               Row<f32>{ &S::grassDistance,        { 0.60f,  0.80f,  1.00f,  1.25f,  1.50f } } },
            { "Sun shadow detail (levels)",   Row<f32>{ &S::shadowDetail,         { -1.00f, -0.50f, 0.00f,  0.00f,  0.50f } } },
            { "Contact shadows",              Row<bool>{ &S::contactShadows,      { false,  true,   true,   true,   true } } },
            { "Contact shadow steps",         Row<u32>{ &S::contactShadowSteps,   { 8u,     12u,    16u,    16u,    32u } } },
            { "Ambient occlusion slices",     Row<u32>{ &S::gtaoSlices,           { 1u,     1u,     2u,     3u,     4u } } },
            { "Ambient occlusion steps",      Row<u32>{ &S::gtaoSteps,            { 4u,     6u,     6u,     6u,     8u } } },
            { "Near light bounce",            Row<bool>{ &S::shortRangeGi,        { false,  true,   true,   true,   true } } },
            { "Near light bounce, rays",      Row<bool>{ &S::shortRangeGiRays,    { false,  false,  true,   true,   true } } },
            { "Near light bounce steps",      Row<u32>{ &S::shortRangeGiSteps,    { 6u,     6u,     8u,     12u,    16u } } },
            { "Light probe rate",             Row<f32>{ &S::ddgiRate,             { 0.50f,  0.50f,  1.00f,  1.00f,  2.00f } } },
            { "Reflections",                  Row<bool>{ &S::rtReflections,       { false,  true,   true,   true,   true } } },
            { "Many lights (ReSTIR)",         Row<bool>{ &S::manyLights,          { false,  true,   true,   true,   true } } },
            { "Fog grid",                     Row<u32>{ &S::fogQuality,           { 0u,     1u,     2u,     3u,     4u } } },
            { "Fog temporal amortization",    Row<bool>{ &S::fogTemporalAmortize, { true,  true,   true,   true,   false } } },
            { "Cloud steps",                  Row<u32>{ &S::cloudSteps,           { 32u,    48u,    64u,    96u,    160u } } },
            { "Motion blur",                  Row<bool>{ &S::motionBlur,          { false,  true,   true,   true,   true } } },
            { "Characters with strands",      Row<u32>{ &S::furStrandCharacters,  { 1u,     2u,     8u,     8u,     8u } } },
            { "Narrowest strand (px)",        Row<f32>{ &S::furMinPixels,         { 1.00f,  0.85f,  0.70f,  0.60f,  0.45f } } },
            { "Rain drops",                   Row<u32>{ &S::rainDrops,            { 16384u, 32768u, 65536u, 98304u, 131072u } } },
            { "Rain splashes",                Row<bool>{ &S::rainSplashes,        { false,  true,   true,   true,   true } } },
        };

        bool same(bool a, bool b) { return a == b; }
        bool same(u32 a, u32 b) { return a == b; }
        bool same(f32 a, f32 b) { return std::abs(a - b) < 1e-3f; }
    }

    void applyQualityPreset(RenderSettings& settings, QualityPreset preset)
    {
        for (const Setting& s : kTable)
            std::visit([&](const auto& row) { settings.*row.field = row.values[static_cast<u32>(preset)]; }, s.row);
    }

    std::optional<QualityPreset> activeQualityPreset(const RenderSettings& settings)
    {
        for (u32 p = 0; p < kQualityPresets; ++p)
        {
            bool all = true;
            for (const Setting& s : kTable)
            {
                const auto* scale = std::get_if<Row<f32>>(&s.row);
                if (scale && scale->field == &S::renderScale && settings.dynamicResolution) continue;
                all = all && std::visit([&](const auto& row) { return same(settings.*row.field, row.values[p]); }, s.row);
            }
            if (all) return static_cast<QualityPreset>(p);
        }
        return std::nullopt;
    }

    std::optional<QualityPreset> parseQualityPreset(std::string_view name)
    {
        for (u32 p = 0; p < kQualityPresets; ++p)
        {
            const std::string_view n = kQualityPresetNames[p];
            if (std::equal(n.begin(), n.end(), name.begin(), name.end(), [](unsigned char a, unsigned char b) { return std::tolower(a) == std::tolower(b); }))
                return static_cast<QualityPreset>(p);
        }
        return std::nullopt;
    }

    std::string describeQualityPresets()
    {
        std::string out;
        for (const Setting& s : kTable)
        {
            out += s.name;
            std::visit([&](const auto& row) {
                for (const auto& v : row.values)
                {
                    if constexpr (std::is_same_v<std::decay_t<decltype(v)>, bool>) out += v ? " | on" : " | off";
                    else out += std::format(" | {}", v);
                }
            }, s.row);
            out += '\n';
        }
        return out;
    }

    std::string checkQualityPresets()
    {
        // High must be the look everything is tuned for: the defaults, apart from the render scale.
        RenderSettings high{};
        applyQualityPreset(high, QualityPreset::High);
        RenderSettings expected{};
        expected.renderScale = high.renderScale;
        for (const Setting& s : kTable)
            if (!std::visit([&](const auto& row) { return same(high.*row.field, expected.*row.field); }, s.row))
                return std::format("High differs from the default in '{}'", s.name);
        for (u32 p = 0; p < kQualityPresets; ++p)
        {
            RenderSettings r{};
            applyQualityPreset(r, static_cast<QualityPreset>(p));
            if (activeQualityPreset(r) != static_cast<QualityPreset>(p)) return "a preset isn't recognised";
            if (parseQualityPreset(kQualityPresetNames[p]) != static_cast<QualityPreset>(p)) return "a name isn't recognised";
            r.gtaoSlices = 7;
            if (activeQualityPreset(r)) return "changed settings pass as a preset";
        }
        if (parseQualityPreset("Lo") || parseQualityPreset("")) return "a wrong name passes";
        return {};
    }
}
