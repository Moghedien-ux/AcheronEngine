#pragma once
// T21.5: which camera the player sees through. Normally that is the player's own; a CameraComponent with a priority above 0 takes
// over while it has one (the highest wins) and the view glides there and back in its blend time.

#include <Acheron/World/Scene.h>

namespace acheron::world
{
    struct CameraView
    {
        DVec3 position{};
        f32 yaw{ 0.0f }, pitch{ 0.0f }, fovDegrees{ 60.0f };
        f32 clear{ 0.0f };  // T25.7: m before the lens that hold no air: a flat picture is taken from far away
        [[nodiscard]] Vec3 forward() const noexcept;
    };

    // T24.3: what a cutscene shows. It comes before every camera of the scene.
    struct CameraShot
    {
        CameraView view{};
        f32 blend{ 0.0f }, back{ 0.0f };  // seconds to get there and back
        u32 number{ 0 };                  // another one: the picture jumps
    };

    class GameCamera
    {
    public:
        // `base`: the player's camera this frame. Call after Scene::updateTransforms. Blend times run in real seconds.
        [[nodiscard]] CameraView update(const Scene& scene, const CameraView& base, f32 dt, const CameraShot* shot = nullptr, i32 player = 1);  // T25.7: whose cameras count, 1 .. 4
        void reset() { *this = {}; }
        [[nodiscard]] bool overridden() const noexcept { return m_source != ecs::kNullEntity || m_inShot || m_left > 0.0f; }
        [[nodiscard]] bool cut() const noexcept { return m_cut; }  // jumped in this frame: temporal effects start over

    private:
        ecs::EntityId m_source{ ecs::kNullEntity };
        CameraView m_from{}, m_shown{};
        f32 m_left{ 0.0f }, m_blend{ 0.0f }, m_back{ 0.0f };
        bool m_started{ false }, m_cut{ false }, m_inShot{ false };
        u32 m_shot{ 0 };
    };
}
