#pragma once

#include <Acheron/Core/Types.h>
#include <Acheron/Math/Math.h>
#include <vector>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — Crowd System
    //
    // Lightweight ambient crowds for settlements/markets in open-world scenes.
    // Agents seek waypoints with local separation, then pick a new
    // waypoint within the region once they arrive.
    // ---------------------------------------------------------------------------

    struct CrowdAgent
    {
        Vec3 pos{ Vec3::zero() };
        Vec3 vel{ Vec3::zero() };
        Vec3 target{ Vec3::zero() };
    };

    class CrowdSystem final
    {
    public:
        void spawn(u32 count, const Vec3& center, f32 spread, u32 seed = 2024u) noexcept;
        void update(f32 dt, f32 maxSpeed = 1.6f, f32 separationRadius = 0.8f) noexcept;

        [[nodiscard]] const std::vector<CrowdAgent>& agents() const noexcept { return m_agents; }
        [[nodiscard]] u32 size() const noexcept { return static_cast<u32>(m_agents.size()); }
        void clear() noexcept { m_agents.clear(); }

    private:
        void assignTarget(CrowdAgent& a) noexcept;

        std::vector<CrowdAgent> m_agents;
        Vec3 m_center{ Vec3::zero() };
        f32 m_spread{ 4.0f };
        u32 m_seed{ 2024u };
    };
}