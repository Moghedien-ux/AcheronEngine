#include <Acheron/Content/ClusterCuller.h>

#include <array>

namespace acheron
{
    namespace
    {
        struct Clip4
        {
            f32 x, y, z, w;
        };

        // Row-vector transform: clip = [p,1] * M
        Clip4 transform(const Mat4& M, const Vec3& p) noexcept
        {
            const auto& m = M.m;
            return Clip4{
                p.x * m._11 + p.y * m._21 + p.z * m._31 + m._41,
                p.x * m._12 + p.y * m._22 + p.z * m._32 + m._42,
                p.x * m._13 + p.y * m._23 + p.z * m._33 + m._43,
                p.x * m._14 + p.y * m._24 + p.z * m._34 + m._44,
            };
        }
    }

    bool ClusterCuller::isVisible(const AABB& bounds, const Mat4& viewProj)
    {
        if (!bounds.isValid()) return false;

        const Vec3 mn = bounds.min;
        const Vec3 mx = bounds.max;
        const std::array<Vec3, 8> corners = {{
            { mn.x, mn.y, mn.z }, { mx.x, mn.y, mn.z }, { mn.x, mx.y, mn.z }, { mx.x, mx.y, mn.z },
            { mn.x, mn.y, mx.z }, { mx.x, mn.y, mx.z }, { mn.x, mx.y, mx.z }, { mx.x, mx.y, mx.z },
        }};

        f32 minX = 1e30f, maxX = -1e30f, minY = 1e30f, maxY = -1e30f, minZ = 1e30f, maxZ = -1e30f;
        bool anyBehind = false;
        bool anyFront = false;
        for (const Vec3& c : corners)
        {
            const Clip4 clip = transform(viewProj, c);
            if (clip.w <= 1e-6f)
            {
                anyBehind = true;
                continue;
            }
            anyFront = true;
            const f32 invW = 1.0f / clip.w;
            const f32 nx = clip.x * invW;
            const f32 ny = clip.y * invW;
            const f32 nz = clip.z * invW;
            minX = (std::min)(minX, nx); maxX = (std::max)(maxX, nx);
            minY = (std::min)(minY, ny); maxY = (std::max)(maxY, ny);
            minZ = (std::min)(minZ, nz); maxZ = (std::max)(maxZ, nz);
        }

        if (!anyFront) return false;  // entirely behind the eye
        if (anyBehind) return true;   // straddles the eye plane -> conservative keep

        if (maxX < -1.0f || minX > 1.0f) return false;
        if (maxY < -1.0f || minY > 1.0f) return false;
        if (maxZ < -1.0f || minZ > 1.0f) return false;
        return true;
    }

    std::vector<u32> ClusterCuller::cull(const MeshClusterSet& set, const Mat4& viewProj)
    {
        std::vector<u32> visible;
        visible.reserve(set.clusters.size());
        for (usize i = 0; i < set.clusters.size(); ++i)
            if (isVisible(set.clusters[i].bounds, viewProj))
                visible.push_back(static_cast<u32>(i));
        return visible;
    }
}