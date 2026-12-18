#include <Acheron/VFX/ClothSimulator.h>

#include <cmath>

namespace acheron
{
    void ClothSimulator::reset(u32 cols, u32 rows, f32 spacing, const Vec3& origin, bool pinTopRow) noexcept
    {
        m_cols = cols;
        m_rows = rows;
        m_spacing = spacing;
        m_pos.assign(static_cast<size_t>(cols) * rows, Vec3::zero());
        m_prev = m_pos;
        m_pinned.assign(m_pos.size(), false);

        for (u32 r = 0; r < rows; ++r)
        {
            for (u32 c = 0; c < cols; ++c)
            {
                const size_t i = static_cast<size_t>(r) * cols + c;
                m_pos[i] = Vec3(origin.x + static_cast<f32>(c) * spacing,
                                origin.y,
                                origin.z + static_cast<f32>(r) * spacing);
                m_prev[i] = m_pos[i];
                m_pinned[i] = pinTopRow && (r == 0);
            }
        }
    }

    void ClothSimulator::update(f32 dt, const Vec3& wind, const Vec3& gravity,
                                f32 damping, i32 constraintIterations) noexcept
    {
        if (m_pos.empty() || dt <= 0.0f) return;

        const Vec3 accel = gravity + wind;
        const f32 dt2 = dt * dt;

        for (size_t i = 0; i < m_pos.size(); ++i)
        {
            if (m_pinned[i]) continue;
            const Vec3 vel = (m_pos[i] - m_prev[i]) * damping;
            m_prev[i] = m_pos[i];
            m_pos[i] = m_pos[i] + vel + accel * dt2;
        }

        for (i32 it = 0; it < constraintIterations; ++it) solve();
    }

    void ClothSimulator::solve() noexcept
    {
        auto constrain = [this](u32 a, u32 b)
        {
            const Vec3 delta = m_pos[b] - m_pos[a];
            const f32 dist = delta.length();
            if (dist < 1e-6f) return;
            const f32 diff = (dist - m_spacing) / dist * 0.5f;
            const Vec3 correction = delta * diff;
            if (!m_pinned[a]) m_pos[a] += correction;
            if (!m_pinned[b]) m_pos[b] -= correction;
        };

        for (u32 r = 0; r < m_rows; ++r)
        {
            for (u32 c = 0; c < m_cols; ++c)
            {
                const u32 i = r * m_cols + c;
                if (c + 1 < m_cols) constrain(i, i + 1);
                if (r + 1 < m_rows) constrain(i, i + m_cols);
            }
        }
    }
}