#pragma once

#include <Acheron/Core/Types.h>
#include <Acheron/Math/Math.h>
#include <Acheron/World/HierarchicalCellStreamer.h>
#include <set>
#include <tuple>
#include <vector>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — World Stream Driver
    //
    // Drives world partition streaming from the hierarchical cell streamer:
    // each update diffs the active cell set against the previous frame to emit
    // load (newly active) and unload (no longer active) cell lists that the
    // scene/asset loaders consume.
    // ---------------------------------------------------------------------------

    struct CellDelta
    {
        std::vector<StreamCell> load;
        std::vector<StreamCell> unload;
    };

    class WorldStreamDriver final
    {
    public:
        void configure(i32 maxLevel, f32 baseCellSize, f32 baseRadius) noexcept;
        void setFocus(const Vec3& focus) noexcept;
        CellDelta update() noexcept;

        [[nodiscard]] const std::vector<StreamCell>& active() const noexcept { return m_streamer.activeCells(); }
        [[nodiscard]] u32 totalLoaded() const noexcept { return m_totalLoaded; }

    private:
        static std::tuple<i32, i32, i32> key(const StreamCell& c) noexcept { return { c.level, c.cx, c.cz }; }

        HierarchicalCellStreamer m_streamer;
        std::set<std::tuple<i32, i32, i32>> m_prev;
        u32 m_totalLoaded{ 0 };
    };
}