#include <Acheron/RHI/IndirectDrawBuilder.h>

#include <unordered_map>

namespace acheron::rhi
{
    std::vector<IndirectDraw> IndirectDrawBuilder::build(const std::vector<IndirectInstance>& instances)
    {
        std::vector<IndirectDraw> draws;
        if (instances.empty()) return draws;

        std::unordered_map<u32, usize> meshToDraw;
        draws.reserve(instances.size());

        u32 baseInstance = 0;
        for (const IndirectInstance& inst : instances)
        {
            auto it = meshToDraw.find(inst.meshId);
            if (it == meshToDraw.end())
            {
                IndirectDraw d{};
                d.meshId       = inst.meshId;
                d.indexCount   = inst.indexCount;
                d.startIndex   = inst.startIndex;
                d.baseVertex   = inst.baseVertex;
                d.instanceCount = 1;
                d.baseInstance = baseInstance;
                meshToDraw.emplace(inst.meshId, draws.size());
                draws.push_back(d);
            }
            else
            {
                draws[it->second].instanceCount += 1;
            }
            ++baseInstance;
        }
        return draws;
    }
}