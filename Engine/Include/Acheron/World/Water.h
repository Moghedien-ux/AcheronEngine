#pragma once
// T25.2: where the water is, for things that float, swim and dive: the sea with its waves, rivers and lakes. The same waves as in the
// picture (OceanSystem), from those of them that carry nearly all of the height.

#include <Acheron/World/Scene.h>
#include <span>
#include <vector>

namespace acheron::world
{
    struct WaterPoint
    {
        bool wet{ false };   // there is water above or below this place
        f32 level{ 0.0f };   // height of the surface in the world
        Vec3 flow{};         // m/s, at the surface: the current, and in the sea the to and fro of the waves
        f32 depthOf{ 0.0f }; // how fast the to and fro ends below the surface: metres to a third
    };

    class WaterField
    {
    public:
        // Takes over what changed. `seconds`: the clock the waves are drawn with (Scene::playTime).
        void update(Scene& scene, f64 seconds);
        [[nodiscard]] bool any() const noexcept { return m_sea || !m_lakes.empty() || !m_rivers.empty(); }
        [[nodiscard]] bool sea() const noexcept { return m_sea; }
        [[nodiscard]] f32 highest() const noexcept { return m_highest; }  // no water reaches above it
        // `below`: how far under the surface a place may be and still count as in a river or lake.
        void sample(std::span<const DVec3> at, WaterPoint* out) const;
        [[nodiscard]] WaterPoint sample(const DVec3& at) const { WaterPoint p; sample({ &at, 1 }, &p); return p; }
        [[nodiscard]] u32 waves() const noexcept { return static_cast<u32>(m_waves.size() * 4); }

    private:
        struct Wave4 { f32 kx[4], kz[4], dx[4], dz[4], amp[4], phase[4], omega[4]; u32 domain[4]; };
        struct Lake { DVec3 at{}; f32 level{ 0 }, radius{ 0 }, depth{ 0 }; };
        struct River
        {
            u64 made{ 0 };
            DVec3 origin{};
            f32 speed{ 1 }, depth{ 1 };
            std::vector<Vec4> points;  // from origin; w half width
            struct Box { f32 x0, z0, x1, z1; };
            std::vector<Box> boxes;    // of 32 pieces each
        };
        void makeWaves(const OceanComponent& o);
        void wave(f64 x, f64 z, Vec3& moved, Vec3& speed) const;

        bool m_sea{ false };
        f32 m_seaLevel{ 0 }, m_highest{ -1e30f }, m_seconds{ 0 };
        f32 m_made[8]{};
        f32 m_domain[3]{ 1, 1, 1 };
        std::vector<Wave4> m_waves;
        std::vector<Lake> m_lakes;
        std::vector<River> m_rivers;
        std::vector<Vec4> m_knots;
    };

    [[nodiscard]] std::string checkWater();  // self-test, empty when everything is right
}
