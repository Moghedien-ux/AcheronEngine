#pragma once

#include <Acheron/Core/Types.h>
#include <Acheron/Math/Math.h>
#include <Acheron/Scene/Scene.h>

namespace acheron
{
    class WaterSystem final
    {
    public:
        [[nodiscard]] static f32 sampleWaveHeight(
            f32 worldX,
            f32 worldZ,
            const EnvironmentSettings& env,
            f32 elapsedTime) noexcept;

        [[nodiscard]] static Vec3 sampleWaveNormal(
            f32 worldX,
            f32 worldZ,
            const EnvironmentSettings& env,
            f32 elapsedTime) noexcept;

        // Evaluates multi-pontoon Archimedes buoyancy, hydrostatic torque, wave-normal tilt
        // and hydrodynamic linear/angular damping for all dynamic BuoyancyComponent bodies.
        static u32 updateBuoyancy(Scene& scene, f32 dt, f32 elapsedTime);
    };
}
