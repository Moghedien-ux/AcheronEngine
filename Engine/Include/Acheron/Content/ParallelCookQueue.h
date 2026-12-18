#pragma once

#include <Acheron/Assets/CookedAssetStore.h>
#include <Acheron/Assets/UsdMeshLoader.h>
#include <Acheron/Core/Types.h>
#include <string>
#include <vector>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — Parallel Cook Queue
    //
    // Scale-out cook stage: submits source meshes and cooks them across worker
    // threads, then stores the results. Models a (local) distributed cook farm.
    // ---------------------------------------------------------------------------

    class ParallelCookQueue final
    {
    public:
        void submit(std::string name, const UsdMeshData& usd) noexcept;
        [[nodiscard]] u32 pending() const noexcept { return static_cast<u32>(m_jobs.size()); }

        // Cook all jobs using up to threadCount workers. Returns jobs cooked.
        u32 processAll(CookedAssetStore& store, u32 threadCount = 4u);
        void clear() noexcept { m_jobs.clear(); }

    private:
        struct Job
        {
            std::string name;
            UsdMeshData usd;
        };

        std::vector<Job> m_jobs;
    };
}