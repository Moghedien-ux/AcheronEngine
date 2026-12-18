#pragma once

#include <Acheron/Core/Types.h>
#include <Acheron/Math/Math.h>
#include <vector>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — Spring Bone Chain
    //
    // Lightweight secondary animation (Verlet + rest-pose spring) for hair,
    // capes, antennae and machine cables. Root bone is pinned; children lag and
    // sway under gravity/wind, then settle back toward the rest pose.
    // ---------------------------------------------------------------------------

    class SpringBoneChain final
    {
    public:
        void reset(const std::vector<Vec3>& restPositions, f32 stiffness = 6.0f, f32 damping = 0.90f) noexcept;
        void update(f32 dt, const Vec3& gravity, const Vec3& wind) noexcept;

        [[nodiscard]] const std::vector<Vec3>& positions() const noexcept { return m_pos; }
        [[nodiscard]] u32 size() const noexcept { return static_cast<u32>(m_pos.size()); }
        void clear() noexcept { m_pos.clear(); m_prev.clear(); m_rest.clear(); m_pinned.clear(); }

    private:
        std::vector<Vec3> m_pos;
        std::vector<Vec3> m_prev;
        std::vector<Vec3> m_rest;
        std::vector<bool> m_pinned;
        f32 m_stiffness{ 6.0f };
        f32 m_damping{ 0.90f };
    };
}