#include <Acheron/World/HierarchicalCellStreamer.h>

#include <algorithm>
#include <cmath>

namespace acheron
{
    void HierarchicalCellStreamer::configure(i32 maxLevel, f32 baseCellSize, f32 baseRadius) noexcept
    {
        m_maxLevel = std::max(0, maxLevel);
        m_baseCellSize = std::max(0.1f, baseCellSize);
        m_baseRadius = std::max(1.0f, baseRadius);
        m_dirty = true;
    }

    void HierarchicalCellStreamer::setFocus(const Vec3& focus) noexcept
    {
        m_focus = focus;
        m_dirty = true;
    }

    StreamCell HierarchicalCellStreamer::cellFor(const Vec3& worldPos) const noexcept
    {
        StreamCell c;
        c.level = 0;
        c.cx = static_cast<i32>(std::floor(worldPos.x / m_baseCellSize));
        c.cz = static_cast<i32>(std::floor(worldPos.z / m_baseCellSize));
        return c;
    }

    void HierarchicalCellStreamer::update() noexcept
    {
        if (!m_dirty) return;
        m_dirty = false;
        m_active.clear();

        for (i32 level = 0; level <= m_maxLevel; ++level)
        {
            const f32 cellSize = m_baseCellSize * static_cast<f32>(1 << level);
            const f32 radius = m_baseRadius * static_cast<f32>(1 << level);
            const i32 fcx = static_cast<i32>(std::floor(m_focus.x / cellSize));
            const i32 fcz = static_cast<i32>(std::floor(m_focus.z / cellSize));
            const i32 range = static_cast<i32>(std::ceil(radius / cellSize));
            const f32 rSq = radius * radius;

            for (i32 dz = -range; dz <= range; ++dz)
            {
                for (i32 dx = -range; dx <= range; ++dx)
                {
                    const i32 cx = fcx + dx;
                    const i32 cz = fcz + dz;
                    const f32 centerX = (static_cast<f32>(cx) + 0.5f) * cellSize;
                    const f32 centerZ = (static_cast<f32>(cz) + 0.5f) * cellSize;
                    const f32 ddx = centerX - m_focus.x;
                    const f32 ddz = centerZ - m_focus.z;
                    if (ddx * ddx + ddz * ddz > rSq) continue;
                    m_active.push_back(StreamCell{ level, cx, cz });
                }
            }
        }

        m_stats.activeCells = static_cast<u32>(m_active.size());
        m_stats.maxLevel = static_cast<u32>(m_maxLevel);
        m_stats.focusX = m_focus.x;
        m_stats.focusZ = m_focus.z;
    }
}