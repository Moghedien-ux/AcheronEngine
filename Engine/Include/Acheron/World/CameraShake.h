#pragma once
// =====================================================================================
// T16.3 — Reusable trauma-based deterministic camera shake (Squirrel Eiserloh, GDC 2016:
// "Math for Game Programmers: Juicing Your Cameras With Math").
//
// Trauma lives in [0, 1] and decays linearly over time; shake intensity is trauma^2
// (sharp impact punch, smooth settle). Six independent deterministic 1D smooth gradient
// noise channels drive pitch, yaw, roll and small local XYZ translation offsets.
// Usable from animation events, AcheronScript (`addCameraShake`), Editor and Game.
// =====================================================================================

#include <Acheron/World/Components.h>
#include <Acheron/World/Scene.h>
#include <string>

namespace acheron::world
{
    // Deterministic 1D C1-smooth gradient noise in [-1, 1].
    [[nodiscard]] f32 cameraShakeNoise1D(f32 x, u32 seed) noexcept;

    // Advances trauma decay and noise clock for one shake component.
    void stepCameraShake(CameraShakeComponent& shake, f32 dt) noexcept;

    // Steps every CameraShakeComponent in `scene`.
    void updateSceneCameraShakes(Scene& scene, f32 dt) noexcept;

    // Adds `trauma` (clamped to [0, 1]) to all enabled CameraShakeComponents in `scene`.
    // Returns the number of camera shake components triggered.
    u32 triggerSceneCameraShake(Scene& scene, f32 trauma) noexcept;

    // Resets trauma and offsets on all CameraShakeComponents in `scene`.
    void resetSceneCameraShakes(Scene& scene) noexcept;

    void setCameraShakeStrength(f32 strength) noexcept;  // T25.10: the player's, 0..1, for all of them

    // Applies the component's current rotational and translational shake to a camera basis.
    void applyCameraShake(const CameraShakeComponent& shake, DVec3& position, Vec3& forward, Vec3& up) noexcept;

    // Self-test verifying determinism, bounds, quadratic trauma response and decay.
    [[nodiscard]] std::string checkCameraShake();
}
