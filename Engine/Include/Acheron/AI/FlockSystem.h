#pragma once

#include <Acheron/Core/Types.h>
#include <Acheron/Math/Math.h>
#include <vector>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — Flocking (Boids) System
    //
    // Separation / alignment / cohesion + attractor seek. Used for bird flocks,
    // insect swarms and ambient wildlife in open-world scenes.
    // ---------------------------------------------------------------------------

    struct Boid
    {
        Vec3 pos{ Vec3::zero() };
        Vec3 vel{ Vec3::zero() };
    };

    class FlockSystem final
    {
    public:
        void spawn(u32 count, const Vec3& center, f32 spread, u32 seed = 1337u) noexcept;
        void update(f32 dt, const Vec3& attractor, f32 perception = 2.0f,
                    f32 maxSpeed = 3.0f, f32 maxForce = 5.0f) noexcept;

        [[nodiscard]] const std::vector<Boid>& boids() const noexcept { return m_boids; }
        [[nodiscard]] u32 size() const noexcept { return static_cast<u32>(m_boids.size()); }
        void clear() noexcept { m_boids.clear(); }

    private:
        std::vector<Boid> m_boids;
    };
}