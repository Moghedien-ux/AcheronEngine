#include <Acheron/Content/CookJobQueue.h>

namespace acheron
{
    void CookJobQueue::submit(std::string name, const UsdMeshData& usd) noexcept
    {
        m_jobs.push_back(Job{ std::move(name), usd });
    }

    u32 CookJobQueue::processAll(CookedAssetStore& store)
    {
        u32 cooked = 0;
        for (const Job& j : m_jobs)
        {
            store.store(j.name, CookPipeline::cookUsd(j.usd));
            ++cooked;
        }
        m_jobs.clear();
        return cooked;
    }
}