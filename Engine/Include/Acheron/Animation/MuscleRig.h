#pragma once

#include <Acheron/Core/Types.h>
#include <Acheron/Math/Math.h>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — Procedural Muscle Rig
    //
    // Adds a muscle bulge along the surface normal proportional to activation,
    // layered over skinning for anatomical secondary motion.
    // ---------------------------------------------------------------------------

    class MuscleRig final
    {
    public:
        static Vec3 deform(const Vec3& base, const Vec3& normal, f32 bulge, f32 activation) noexcept
        {
            return base + normal * (bulge * activation);
        }
    };
}