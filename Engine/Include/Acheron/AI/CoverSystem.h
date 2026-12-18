#pragma once

#include <Acheron/Core/Types.h>
#include <Acheron/Math/Math.h>
#include <vector>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — Cover System
    //
    // Registry of cover points (position + facing normal + quality) with
    // best-cover selection relative to a threat, for open-world stealth AI.
    // ---------------------------------------------------------------------------

    struct CoverPoint
    {
        Vec3 pos{ Vec3::zero() };
        Vec3 normal{ 0.0f, 0.0f, 1.0f };
        f32  quality{ 1.0f };
    };

    class CoverSystem final
    {
    public:
        void addCover(const Vec3& pos, const Vec3& normal, f32 quality = 1.0f) noexcept;

        // Best cover within radius of `from` relative to `threat`. Returns a
        // point with quality < 0 if none found.
        [[nodiscard]] CoverPoint findBest(const Vec3& from, const Vec3& threat, f32 radius) const noexcept;

        [[nodiscard]] const std::vector<CoverPoint>& points() const noexcept { return m_points; }
        [[nodiscard]] u32 count() const noexcept { return static_cast<u32>(m_points.size()); }
        void clear() noexcept { m_points.clear(); }

    private:
        std::vector<CoverPoint> m_points;
    };
}