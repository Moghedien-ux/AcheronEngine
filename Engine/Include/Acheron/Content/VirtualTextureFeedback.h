#pragma once

#include <Acheron/Content/TextureStreaming.h>
#include <Acheron/Core/Types.h>
#include <vector>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — Virtual Texture Feedback Bridge
    //
    // Connects a GPU virtual-texture feedback buffer (tile coords read back each
    // frame) to the VirtualTexturePageTable: requests the needed pages and
    // reports the cache misses that must be streamed in from disk.
    // ---------------------------------------------------------------------------

    class VirtualTextureFeedback final
    {
    public:
        explicit VirtualTextureFeedback(VirtualTexturePageTable& pageTable) noexcept;

        // Feed this frame's feedback coords. Returns the coords that were not
        // resident (misses) and are now queued/requested.
        std::vector<TexturePageCoord> process(const std::vector<TexturePageCoord>& feedback, u64 pageBytes);

        [[nodiscard]] u32 lastMisses() const noexcept { return m_lastMisses; }

    private:
        VirtualTexturePageTable& m_pageTable;
        u32 m_lastMisses{ 0 };
    };
}