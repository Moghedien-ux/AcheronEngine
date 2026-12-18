#include <Acheron/Content/MeshletIndirectBuilder.h>

namespace acheron
{
    std::vector<IndirectDrawArgs> MeshletIndirectBuilder::build(const std::vector<u32>& visibleMeshletIds,
                                                                const std::vector<u32>& indexCounts,
                                                                const std::vector<u32>& firstIndices)
    {
        std::vector<IndirectDrawArgs> args;
        args.reserve(visibleMeshletIds.size());
        for (const u32 id : visibleMeshletIds)
        {
            if (id >= indexCounts.size()) continue;
            IndirectDrawArgs a;
            a.indexCount = indexCounts[id];
            a.instanceCount = 1u;
            a.firstIndex = id < firstIndices.size() ? firstIndices[id] : 0u;
            a.baseVertex = 0u;
            a.baseInstance = id;
            args.push_back(a);
        }
        return args;
    }
}