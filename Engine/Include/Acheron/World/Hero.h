#pragma once
// =====================================================================================
// T16.2: the playable character. HeroComponent sits next to a CharacterController on the root of a
// creature (CreatureGenerator.h). Every frame `updateHeroes` turns the movement of the root into a
// pose: a gait computed from the distance walked, legs solved onto the ground, a body that leans.
// HeroCamera follows on a spring arm. Docs/Showcase.md, section T16.2.
// =====================================================================================

#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/World/Scene.h>
#include <string>

namespace acheron::world
{
    // The whole character: controller, hero, body, eyes, mouth and cape.
    ecs::EntityId spawnHero(Scene& scene, content::AssetDatabase& assets, const DVec3& position, f32 yawDegrees, bool cape = true);
    // The first hero a player steers; kNullEntity if there is none.
    [[nodiscard]] ecs::EntityId findPlayerHero(const Scene& scene);

    // Call after the physics step and before anim::updateSceneAnimations. `lookDirection`: where the player looks.
    // `simulated` false (the editor while nothing plays): no physics tells who stands on the ground, so all of them do.
    void updateHeroes(Scene& scene, const content::AssetDatabase& assets, f32 dt, const Vec3& lookDirection, bool simulated = true);

    // T22.4: registers procedural Hero locomotion clips (walk, run, sprint, turn, jump, land) used by HeroLocomotion.achanimgraph.
    void ensureHeroLocomotionClips(content::AssetDatabase& assets);
    bool loadHeroClip(content::AssetDatabase& assets, u64 id);
    // T22.4: applies ground-height Foot IK, planted foot locking, lean/bank and landing squash after Stage 1 evaluates the graph.
    void applyHeroGrounding(const Scene& scene, ecs::EntityId meshEntity, const content::SkeletonAsset& skel, f32 dt, anim::Pose& pose);

    // Steers a hero through walk, run, sprint, turns, jumps and stops (--hero-demo). `time` in seconds.
    void driveHeroDemo(Scene& scene, ecs::EntityId hero, f64 time);

    struct HeroCamera
    {
        f32 yaw{ 0.0f };
        f32 pitch{ -0.16f };
        f32 distance{ 3.4f };

        // Results
        DVec3 position{};
        Vec3 forward{ 0, 0, 1 };
        f32 fovDegrees{ 55.0f };
        [[nodiscard]] f32 foliageFade() const noexcept { return 0.8f * m_arm; }  // RenderView::foliageNearFade

        void look(f32 dx, f32 dy, f32 radiansPerPixel = 0.0022f);
        void zoom(f32 steps);
        void reset(Scene& scene, ecs::EntityId hero);  // behind the hero, at once
        void update(Scene& scene, ecs::EntityId hero, f32 dt);

    private:
        DVec3 m_pivot{};
        f32 m_arm{ 3.4f };
        f32 m_lift{ 0.0f };
        f32 m_untouched{ 0.0f };
        bool m_started{ false };
    };

    // Self-test: feet stay where they stand, legs reach, the camera stays out of walls. Empty = fine.
    [[nodiscard]] std::string checkHero(content::AssetDatabase& assets);
}
