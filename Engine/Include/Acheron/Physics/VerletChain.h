#pragma once

#include <Acheron/Core/Types.h>
#include <Acheron/Math/Math.h>
#include <vector>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — Verlet Chain
    //
    // Generic engine physics primitive: a chain of point masses integrated with
    // Verlet and held together by fixed-length distance constraints. Endpoint
    // particles can be pinned to world anchors. This is the building block a game
    // uses for ropes, cables, chains, tethers, zip-lines, etc. — the engine does
    // not assume any particular gameplay use.
    // ---------------------------------------------------------------------------

    class VerletChain final
    {
    public:
        void reset(const Vec3& start, u32 segments, f32 segmentLength) noexcept;

        // Advance the simulation. Pinned endpoints are driven to `startAnchor`
        // / `endAnchor`; set pinnedEnd = false to leave the tail free.
        void update(f32 dt, const Vec3& gravity, const Vec3& startAnchor,
                    const Vec3& endAnchor, bool pinnedEnd = true,
                    f32 damping = 0.98f, i32 iterations = 4) noexcept;

        [[nodiscard]] const std::vector<Vec3>& points() const noexcept { return m_pos; }
        [[nodiscard]] f32 segmentLength() const noexcept { return m_segLen; }
        [[nodiscard]] u32 segmentCount() const noexcept { return static_cast<u32>(m_pos.empty() ? 0u : m_pos.size() - 1u); }
        void clear() noexcept { m_pos.clear(); m_prev.clear(); }

    private:
        std::vector<Vec3> m_pos;
        std::vector<Vec3> m_prev;
        f32 m_segLen{ 0.1f };
    };
}