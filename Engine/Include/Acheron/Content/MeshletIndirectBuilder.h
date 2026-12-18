#pragma once

#include <Acheron/Core/Types.h>
#include <vector>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — Meshlet Indirect Draw Builder
    //
    // Converts a visible meshlet list into GPU indirect draw arguments
    // (indexCount/firstIndex/baseInstance), the bridge from cluster culling to
    // the indirect draw / mesh-shader stage.
    // ---------------------------------------------------------------------------

    struct IndirectDrawArgs
    {
        u32 indexCount{ 0 };
        u32 instanceCount{ 1u };
        u32 firstIndex{ 0u };
        u32 baseVertex{ 0u };
        u32 baseInstance{ 0u };
    };

    class MeshletIndirectBuilder final
    {
    public:
        // indexCounts/firstIndices are indexed by meshlet id.
        static std::vector<IndirectDrawArgs> build(const std::vector<u32>& visibleMeshletIds,
                                                   const std::vector<u32>& indexCounts,
                                                   const std::vector<u32>& firstIndices);
    };
}