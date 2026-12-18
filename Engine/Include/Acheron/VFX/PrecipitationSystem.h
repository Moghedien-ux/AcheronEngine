#pragma once

#include <Acheron/Core/Types.h>
#include <Acheron/Math/Math.h>
#include <vector>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — Precipitation System
    //
    // CPU-driven rain/snow particle volume that follows the camera. Active count
    // scales with WeatherSystem precipitation intensity; particles fall and wrap
    // inside the volume. Feeds GPU instanced precipitation rendering.
    // ---------------------------------------------------------------------------

    struct PrecipParticle
    {
        Vec3 pos{ Vec3::zero() };
        f32 speed{ 1.0f };
    };

    class PrecipitationSystem final
    {
    public:
        void reset(u32 count, const Vec3& volumeCenter, const Vec3& volumeExtents, u32 seed = 99u) noexcept;
        void update(f32 dt, f32 intensity, const Vec3& wind, f32 fallSpeed = 9.0f) noexcept;

        [[nodiscard]] const std::vector<PrecipParticle>& particles() const noexcept { return m_particles; }
        [[nodiscard]] u32 activeCount() const noexcept { return m_active; }
        void clear() noexcept { m_particles.clear(); m_active = 0; }

    private:
        std::vector<PrecipParticle> m_particles;
        Vec3 m_center{ Vec3::zero() };
        Vec3 m_extents{ 10.0f, 10.0f, 10.0f };
        u32 m_active{ 0 };
        u32 m_seed{ 99u };
    };
}