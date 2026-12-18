#include <Acheron/Content/MeshletCuller.h>

#include <algorithm>

namespace acheron
{
    std::vector<u32> MeshletCuller::cull(const std::vector<MeshletBounds>& meshlets,
                                         const Frustum& frustum) noexcept
    {
        std::vector<u32> visible;
        visible.reserve(meshlets.size());

        for (const MeshletBounds& m : meshlets)
        {
            bool inside = true;
            for (const Plane& p : frustum.planes)
            {
                if (p.distanceTo(m.center) < -m.radius)
                {
                    inside = false;
                    break;
                }
            }
            if (inside) visible.push_back(m.meshletId);
        }

        std::sort(visible.begin(), visible.end());
        return visible;
    }
}