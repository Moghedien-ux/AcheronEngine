#pragma once

#include <Acheron/Core/Types.h>
#include <Acheron/Math/Math.h>
#include <vector>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — Cloth Collider
    //
    // Resolves cloth/particle positions against simple collider spheres (and
    // capsules approximated as spheres), pushing vertices outside the collider.
    // CPU side of cloth-vs-world collision.
    // ---------------------------------------------------------------------------

    struct ColliderSphere
    {
        Vec3 center{ Vec3::zero() };
        f32  radius{ 1.0f };
    };

    class ClothCollider final
    {
    public:
        static void resolve(std::vector<Vec3>& positions, const std::vector<ColliderSphere>& spheres) noexcept;
    };
}