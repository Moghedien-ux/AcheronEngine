#pragma once

#include <Acheron/Assets/CookedAssetStore.h>
#include <Acheron/Core/Types.h>
#include <Acheron/World/WorldStreamDriver.h>
#include <set>
#include <tuple>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — World Cell Loader
    //
    // Consumes WorldStreamDriver load/unload deltas and keeps the resident cell
    // set in sync with the CookedAssetStore (loading cooked cell meshes in,
    // evicting them out). Bridges world partition streaming to cooked assets.
    // ---------------------------------------------------------------------------

    class WorldCellLoader final
    {
    public:
        void apply(const CellDelta& delta, CookedAssetStore& store) noexcept;

        [[nodiscard]] u32 activeCellCount() const noexcept { return static_cast<u32>(m_active.size()); }
        [[nodiscard]] u32 totalLoaded() const noexcept { return m_loaded; }
        [[nodiscard]] u32 totalUnloaded() const noexcept { return m_unloaded; }

    private:
        static std::string cellName(const StreamCell& c) noexcept;
        static std::tuple<i32, i32, i32> key(const StreamCell& c) noexcept { return { c.level, c.cx, c.cz }; }

        std::set<std::tuple<i32, i32, i32>> m_active;
        u32 m_loaded{ 0 };
        u32 m_unloaded{ 0 };
    };
}