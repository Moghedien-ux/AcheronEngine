#include <Acheron/World/WorldStreamDriver.h>

namespace acheron
{
    void WorldStreamDriver::configure(i32 maxLevel, f32 baseCellSize, f32 baseRadius) noexcept
    {
        m_streamer.configure(maxLevel, baseCellSize, baseRadius);
        m_prev.clear();
        m_totalLoaded = 0;
    }

    void WorldStreamDriver::setFocus(const Vec3& focus) noexcept
    {
        m_streamer.setFocus(focus);
    }

    CellDelta WorldStreamDriver::update() noexcept
    {
        m_streamer.update();

        std::set<std::tuple<i32, i32, i32>> cur;
        for (const StreamCell& c : m_streamer.activeCells()) cur.insert(key(c));

        CellDelta d;
        for (const auto& k : cur)
            if (m_prev.find(k) == m_prev.end())
                d.load.push_back(StreamCell{ std::get<0>(k), std::get<1>(k), std::get<2>(k) });
        for (const auto& k : m_prev)
            if (cur.find(k) == cur.end())
                d.unload.push_back(StreamCell{ std::get<0>(k), std::get<1>(k), std::get<2>(k) });

        m_totalLoaded += static_cast<u32>(d.load.size());
        m_prev = std::move(cur);
        return d;
    }
}