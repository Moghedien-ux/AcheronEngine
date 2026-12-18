#include <Acheron/Content/ParallelCookQueue.h>

#include <algorithm>
#include <atomic>
#include <thread>

namespace acheron
{
    void ParallelCookQueue::submit(std::string name, const UsdMeshData& usd) noexcept
    {
        m_jobs.push_back(Job{ std::move(name), usd });
    }

    u32 ParallelCookQueue::processAll(CookedAssetStore& store, u32 threadCount)
    {
        const size_t n = m_jobs.size();
        if (n == 0) return 0;

        std::vector<CookedMesh> cooked(n);
        std::atomic<size_t> next{ 0 };
        const u32 workers = static_cast<u32>((std::max)(1u, (std::min)(threadCount, static_cast<u32>(n))));

        auto work = [&]() {
            for (;;)
            {
                const size_t i = next.fetch_add(1u);
                if (i >= n) break;
                cooked[i] = CookPipeline::cookUsd(m_jobs[i].usd);
            }
        };

        if (workers <= 1u)
        {
            work();
        }
        else
        {
            std::vector<std::thread> pool;
            pool.reserve(workers);
            for (u32 w = 0; w < workers; ++w) pool.emplace_back(work);
            for (std::thread& t : pool) t.join();
        }

        for (size_t i = 0; i < n; ++i) store.store(m_jobs[i].name, cooked[i]);
        m_jobs.clear();
        return static_cast<u32>(n);
    }
}