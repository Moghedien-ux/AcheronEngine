#pragma once

#include <Acheron/Assets/CookedAssetStore.h>
#include <Acheron/Assets/UsdMeshLoader.h>
#include <Acheron/Core/Types.h>
#include <string>
#include <vector>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — Cook Job Queue
    //
    // Batches DCC/interchange meshes for cooking: submit() queues source data,
    // processAll() cooks every job into a CookedAssetStore. Models the
    // (distributed) cook stage that turns source assets into runtime blobs.
    // ---------------------------------------------------------------------------

    class CookJobQueue final
    {
    public:
        void submit(std::string name, const UsdMeshData& usd) noexcept;
        [[nodiscard]] u32 pending() const noexcept { return static_cast<u32>(m_jobs.size()); }

        // Cook all queued jobs into the store. Returns the number cooked.
        u32 processAll(CookedAssetStore& store);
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