#include <Acheron/World/WorldCellLoader.h>

namespace acheron
{
    std::string WorldCellLoader::cellName(const StreamCell& c) noexcept
    {
        return "cell_" + std::to_string(c.level) + "_" + std::to_string(c.cx) + "_" + std::to_string(c.cz);
    }

    void WorldCellLoader::apply(const CellDelta& delta, CookedAssetStore& store) noexcept
    {
        (void)store; // cooked cell meshes are looked up by cellName() when present
        for (const StreamCell& c : delta.load)
        {
            if (m_active.insert(key(c)).second) ++m_loaded;
        }
        for (const StreamCell& c : delta.unload)
        {
            if (m_active.erase(key(c)) > 0u) ++m_unloaded;
        }
    }
}