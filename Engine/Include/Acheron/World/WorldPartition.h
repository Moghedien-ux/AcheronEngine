#pragma once

#include <Acheron/Core/Types.h>
#include <Acheron/Math/Math.h>

namespace acheron
{
    class Scene;

    struct WorldPartitionStats
    {
        f32 cellSize{ 24.0f };
        f32 streamRadius{ 115.0f };
        u32 totalCells{ 0 };
        u32 activeCells{ 0 };
        u32 streamedInEntities{ 0 };
        u32 culledEntities{ 0 };
        u32 lod0Count{ 0 };
        u32 lod1Count{ 0 };
        u32 lod2Count{ 0 };
        i32 focusCellX{ 0 };
        i32 focusCellZ{ 0 };
    };

    // Grid-based open-world streaming & distance LOD partition manager.
    // Assigns static props, foliage, rocks, structures, and destructibles into
    // spatial grid cells and dynamically streams cells in/out + updates LOD levels
    // around the active camera or avatar focus point.
    class WorldPartitionSystem final
    {
    public:
        void assignCells(Scene& scene, f32 cellSize = 24.0f);
        void update(Scene& scene, const Vec3& focusPos, f32 streamRadius = 115.0f);

        [[nodiscard]] const WorldPartitionStats& stats() const noexcept { return m_stats; }
        [[nodiscard]] bool enabled() const noexcept { return m_enabled; }
        void setEnabled(bool enabled) noexcept { m_enabled = enabled; }
        void setStreamRadius(f32 radius) noexcept { m_streamRadius = (std::max)(20.0f, radius); }
        [[nodiscard]] f32 streamRadius() const noexcept { return m_streamRadius; }

    private:
        WorldPartitionStats m_stats{};
        f32  m_cellSize{ 24.0f };
        f32  m_streamRadius{ 115.0f };
        bool m_enabled{ true };
    };
}
