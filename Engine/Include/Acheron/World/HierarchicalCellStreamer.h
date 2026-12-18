#pragma once

#include <Acheron/Core/Types.h>
#include <Acheron/Math/Math.h>
#include <vector>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — Hierarchical Cell Streamer
    //
    // HFW-style world partition: a multi-level quadtree of cells where each
    // level L has cell size baseCellSize<<L and stream radius baseRadius<<L.
    // The active set is rebuilt around a focus point, giving coarse cells far
    // away and fine cells up close (world-scale streaming at 10k+ km extents).
    // ---------------------------------------------------------------------------

    struct StreamCell
    {
        i32 level{ 0 };
        i32 cx{ 0 };
        i32 cz{ 0 };
    };

    struct HierarchicalStreamStats
    {
        u32 activeCells{ 0 };
        u32 maxLevel{ 0 };
        f32 focusX{ 0.0f };
        f32 focusZ{ 0.0f };
    };

    class HierarchicalCellStreamer final
    {
    public:
        void configure(i32 maxLevel, f32 baseCellSize, f32 baseRadius) noexcept;
        void setFocus(const Vec3& focus) noexcept;
        void update() noexcept;

        // Finest-level (level 0) cell containing a world position.
        [[nodiscard]] StreamCell cellFor(const Vec3& worldPos) const noexcept;

        [[nodiscard]] const std::vector<StreamCell>& activeCells() const noexcept { return m_active; }
        [[nodiscard]] const HierarchicalStreamStats& stats() const noexcept { return m_stats; }

    private:
        std::vector<StreamCell> m_active;
        HierarchicalStreamStats m_stats{};
        Vec3 m_focus{ Vec3::zero() };
        i32 m_maxLevel{ 0 };
        f32 m_baseCellSize{ 10.0f };
        f32 m_baseRadius{ 15.0f };
        bool m_dirty{ true };
    };
}