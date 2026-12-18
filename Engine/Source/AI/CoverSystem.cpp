#include <Acheron/AI/CoverSystem.h>

#include <algorithm>

namespace acheron
{
    void CoverSystem::addCover(const Vec3& pos, const Vec3& normal, f32 quality) noexcept
    {
        m_points.push_back(CoverPoint{ pos, normal, quality });
    }

    CoverPoint CoverSystem::findBest(const Vec3& from, const Vec3& threat, f32 radius) const noexcept
    {
        CoverPoint best;
        best.quality = -1.0f;
        f32 bestScore = -1e30f;
        const f32 rSq = radius * radius;

        for (const CoverPoint& c : m_points)
        {
            if ((c.pos - from).lengthSq() > rSq) continue;
            const Vec3 away = c.pos - threat;
            const f32 dist = away.length();
            const Vec3 dir = (dist > 1e-5f) ? away / dist : Vec3::zero();
            const f32 align = Vec3::dot(c.normal, dir); // 1 = facing directly away from threat
            const f32 score = dist + c.quality * align;
            if (score > bestScore)
            {
                bestScore = score;
                best = c;
            }
        }
        return best;
    }
}