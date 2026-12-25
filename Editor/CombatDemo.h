#pragma once
// =====================================================================================
// T16.3 — Combat VFX Moment (--combat-demo).
//
// Builds a repeatable, deterministic, looping 9-second combat showcase entirely in C++:
//   * Wet dusk/night stone courtyard with carved pillars, glowing braziers, volumetric
//     height fog + low ground mist volume, and T7.7 Rain wetness & puddles.
//   * Procedural creature (T13.1/T13.3/T13.4/T13.5 fur + cloth cape + morphs) wielding
//     a procedural ornate bronze & glowing-crystal staff attached to HandR with HandL
//     Two-Bone IK grip.
//   * 9.0 s procedural animation clip with AnimEvents ("charge_start", "trail_start",
//     "staff_impact", "trail_end") driving gameplay-like VFX triggers:
//       - Two-point curved glowing staff ribbon (T14.2 EmitterStrip)
//       - Ground shockwave dust ring (T14.1/T14.2 lit flipbook + fog coupling)
//       - Bouncing shattered basalt stones (T14.2 mesh particles + GPU depth collisions)
//       - Blazing spark trails + GPU particle lights + OnCollision bounce embers
//       - Volumetric lit smoke plume catching the flash light in fog
//       - Bright impact flash Point light + staff charge light
//       - Scorch mark decal with jagged glowing radial cracks that cool down
//       - Trauma-based deterministic camera shake (CameraShakeComponent)
//       - Brief slow-motion hit-stop (Scene::timeScale)
//       - T16.4 spline camera path with T14.4 bokeh DoF & T14.3 motion blur
// =====================================================================================

#include <Acheron/Story/Sequence.h>
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Render/WorldRenderer.h>
#include <Acheron/World/Scene.h>

namespace acheron::editor
{
    using story::CinematicKey, story::CinematicSample, story::CinematicSequence;

    struct EditorCamera;

    class CombatDemo
    {
    public:
        static constexpr f32 kCycleSeconds = 9.0f;

        void reset() noexcept;

        // Builds the entire --combat-demo scene in `scene` and registers its procedural meshes/clip.
        void load(world::Scene& scene, content::AssetDatabase& assets, bool combatVfxEnabled);

        // Call BEFORE anim::updateSceneAnimations: computes slow-mo timeScale, drives camera spline
        // (unless user overrode camera via CLI), updates cooling lights/decals and synchronizes VFX state.
        // Returns the scaled simulation dt (`realDt * timeScale`).
        f32 preAnimUpdate(world::Scene& scene, content::AssetDatabase& assets, f32 realDt,
                          bool combatVfxEnabled, bool driveCamera,
                          EditorCamera& outCam, render::DepthOfFieldParams& outDof, bool& outCameraCut);

        // Call AFTER anim::updateSceneAnimations and BEFORE scene.updateTransforms:
        // attaches the staff to HandR, updates HandL Two-Bone IK target, and dispatches AnimEvents.
        void postAnimUpdate(world::Scene& scene, content::AssetDatabase& assets, f32 simDt,
                            bool combatVfxEnabled);

        [[nodiscard]] bool active() const noexcept { return m_active; }
        [[nodiscard]] f32 time() const noexcept { return m_cycleTime; }
        [[nodiscard]] f32 timeScale() const noexcept { return m_timeScale; }
        [[nodiscard]] bool vfxEnabled() const noexcept { return m_vfxApplied; }

        // Self-test verifying clip AnimEvents, procedural staff/shard geometry and camera spline.
        [[nodiscard]] static std::string runSelfTest();

    private:
        void setVfxActive(world::Scene& scene, content::AssetDatabase& assets, bool enable);
        void triggerImpact(world::Scene& scene, f32 trauma);
        void resetCycleState(world::Scene& scene, content::AssetDatabase& assets, bool combatVfxEnabled);
        void attachStaffToHand(world::Scene& scene, const content::AssetDatabase& assets);

        bool m_active{ false };
        bool m_vfxApplied{ true };
        f32  m_cycleTime{ 0.0f };
        f32  m_cameraTime{ 0.0f };
        u32  m_cycleIndex{ 0 };
        f32  m_timeScale{ 1.0f };
        f32  m_slowMoElapsed{ -1.0f };   // >= 0 while slow-motion hit-stop is active (real seconds)
        f32  m_impactAge{ -1.0f };       // >= 0 after staff_impact fires in the current cycle
        f32  m_chargeLevel{ 0.0f };      // 0..1 glowing staff energy ramp
        bool m_charging{ false };
        bool m_ribbonOn{ false };
        bool m_impactFired{ false };
        Vec3 m_impactPos{ 0.15f, 0.0f, 1.10f };

        CinematicSequence m_cameraSeq{};

        // Entity handles
        ecs::EntityId m_creatureRoot{ ecs::kNullEntity };
        ecs::EntityId m_creatureBody{ ecs::kNullEntity };
        ecs::EntityId m_staffRoot{ ecs::kNullEntity };
        ecs::EntityId m_staffCore{ ecs::kNullEntity };
        ecs::EntityId m_staffLight{ ecs::kNullEntity };
        ecs::EntityId m_impactLight{ ecs::kNullEntity };
        ecs::EntityId m_scorchDecal{ ecs::kNullEntity };
        ecs::EntityId m_cameraEntity{ ecs::kNullEntity };

        // Combat VFX particle emitter entities
        ecs::EntityId m_ribbonEmitter{ ecs::kNullEntity };
        ecs::EntityId m_chargeEmitter{ ecs::kNullEntity };
        ecs::EntityId m_shockwaveEmitter{ ecs::kNullEntity };
        ecs::EntityId m_smokeEmitter{ ecs::kNullEntity };
        ecs::EntityId m_sparksEmitter{ ecs::kNullEntity };
        ecs::EntityId m_bounceEmbers{ ecs::kNullEntity };
        ecs::EntityId m_shardsEmitter{ ecs::kNullEntity };

        // Procedural asset IDs
        u64 m_staffShaftMesh{ 0 };
        u64 m_staffCoreMesh{ 0 };
        u64 m_rockShardMesh{ 0 };
        u64 m_staffCoreMat{ 0 };
        u64 m_pillarStoneMat{ 0 };
        u64 m_strikeClipId{ 0 };
        i32 m_handRBone{ -1 };
    };
}
