#include <Acheron/Content/VirtualTextureFeedback.h>

namespace acheron
{
    VirtualTextureFeedback::VirtualTextureFeedback(VirtualTexturePageTable& pageTable) noexcept
        : m_pageTable(pageTable)
    {
    }

    std::vector<TexturePageCoord> VirtualTextureFeedback::process(
        const std::vector<TexturePageCoord>& feedback, u64 pageBytes)
    {
        std::vector<TexturePageCoord> misses;
        for (const TexturePageCoord& c : feedback)
        {
            if (m_pageTable.isResident(c)) continue;
            m_pageTable.requestPage(c, pageBytes);
            misses.push_back(c);
        }
        m_lastMisses = static_cast<u32>(misses.size());
        return misses;
    }
}