#pragma once

#include <Acheron/Core/Types.h>
#include <Acheron/Math/Math.h>
#include <vector>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — Verlet Cloth Simulator
    //
    // CPU position-based dynamics grid for capes, banners and cloth panels.
    // Structural distance constraints + gravity + wind, with a pinned top row.
    // ---------------------------------------------------------------------------

    class ClothSimulator final
    {
    public:
        void reset(u32 cols, u32 rows, f32 spacing, const Vec3& origin, bool pinTopRow = true) noexcept;
        void update(f32 dt, const Vec3& wind, const Vec3& gravity,
                    f32 damping = 0.98f, i32 constraintIterations = 3) noexcept;

        [[nodiscard]] const std::vector<Vec3>& positions() const noexcept { return m_pos; }
        [[nodiscard]] u32 cols() const noexcept { return m_cols; }
        [[nodiscard]] u32 rows() const noexcept { return m_rows; }
        [[nodiscard]] bool empty() const noexcept { return m_pos.empty(); }

    private:
        void solve() noexcept;

        std::vector<Vec3> m_pos;
        std::vector<Vec3> m_prev;
        std::vector<bool> m_pinned;
        u32 m_cols{ 0 };
        u32 m_rows{ 0 };
        f32 m_spacing{ 0.1f };
    };
}