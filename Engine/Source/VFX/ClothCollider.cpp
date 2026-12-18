#include <Acheron/VFX/ClothCollider.h>

namespace acheron
{
    void ClothCollider::resolve(std::vector<Vec3>& positions,
                                const std::vector<ColliderSphere>& spheres) noexcept
    {
        for (Vec3& p : positions)
        {
            for (const ColliderSphere& s : spheres)
            {
                const Vec3 d = p - s.center;
                const f32 len = d.length();
                if (len >= s.radius) continue;
                if (len < 1e-6f) p = s.center + Vec3(s.radius, 0.0f, 0.0f);
                else p = s.center + d * (s.radius / len);
            }
        }
    }
}