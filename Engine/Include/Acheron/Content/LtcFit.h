#pragma once
// T9.9: offline fit of the Linearly Transformed Cosine tables for GGX area lights (Heitz et al. 2016).
// The result is committed as Engine/Source/Content/LtcTables.inl; `AcheronStudio --cook-ltc <file>` rebuilds it.
#include <Acheron/Core/Types.h>
#include <array>
#include <span>
#include <string>

namespace acheron::content
{
    constexpr u32 kLtcSize = 64;  // u = roughness, v = sqrt(1 - n.v)

    // The committed tables, RGBA16F half floats, kLtcSize x kLtcSize.
    [[nodiscard]] std::span<const u16> ltcMatrixTable();     // inverse matrix over its centre element: x' = r x + g z, y' = y, z' = b x + a z
    [[nodiscard]] std::span<const u16> ltcMagnitudeTable();  // r = albedo at F = 1, g = Fresnel-weighted albedo, a = horizon share (AreaLights.hlsli)

    // Split-sum terms of the engine's GGX lobe (D * V_SmithCorrelated * n.l) by numeric integration:
    // [0] albedo at F = 1, [1] the same weighted by (1 - v.h)^5.
    [[nodiscard]] std::array<f32, 2> ltcMagnitude(f32 cosTheta, f32 alpha);

    // Fits both tables (several seconds on all cores) and writes them as half-float C++ initialisers.
    bool cookLtcTables(const std::string& file);
}
