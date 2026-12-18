#include <Acheron/Content/InstanceCuller.h>
#include <Acheron/Content/ClusterCuller.h>

#include <algorithm>
#include <mutex>

namespace acheron
{
    std::vector<u32> InstanceCuller::cull(
        const std::vector<InstanceBounds>& instances,
        const Mat4&                        viewProj,
        JobSystem*                         jobs)
    {
        std::vector<u32> out;
        const usize n = instances.size();
        if (n == 0) return out;
        out.reserve(n);

        if (jobs && jobs->workerCount() > 0)
        {
            std::mutex mu;
            jobs->parallelFor(n, 64, [&](usize begin, usize end) {
                std::vector<u32> local;
                local.reserve(end - begin);
                for (usize i = begin; i < end; ++i)
                    if (ClusterCuller::isVisible(instances[i].bounds, viewProj))
                        local.push_back(instances[i].id);
                std::scoped_lock lock(mu);
                out.insert(out.end(), local.begin(), local.end());
            });
        }
        else
        {
            for (usize i = 0; i < n; ++i)
                if (ClusterCuller::isVisible(instances[i].bounds, viewProj))
                    out.push_back(instances[i].id);
        }

        std::sort(out.begin(), out.end());
        return out;
    }
}