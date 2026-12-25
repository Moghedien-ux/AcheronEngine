#include <Acheron/World/CameraShake.h>
#include <algorithm>
#include <cmath>
#include <format>

namespace acheron::world
{
    namespace
    {
        u32 hashU32(u32 x) noexcept
        {
            x ^= x >> 16;
            x *= 0x7feb352du;
            x ^= x >> 15;
            x *= 0x846ca68bu;
            x ^= x >> 16;
            return x;
        }

        f32 grad1D(i32 cell, u32 seed) noexcept
        {
            const u32 h = hashU32(static_cast<u32>(cell) * 747796405u + seed * 2891336453u + 1013904223u);
            return (static_cast<f32>(h & 0xFFFFu) / 32767.5f) - 1.0f;
        }
    }

    f32 cameraShakeNoise1D(f32 x, u32 seed) noexcept
    {
        const f32 fl = std::floor(x);
        const i32 i0 = static_cast<i32>(fl);
        const f32 t  = x - fl;
        const f32 u  = t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f); // quintic smoothstep (C2)
        const f32 g0 = grad1D(i0, seed);
        const f32 g1 = grad1D(i0 + 1, seed);
        // Smooth blend of lattice gradients with octave detail for crisp yet non-jittery motion
        const f32 n0 = g0 * t + g1 * (t - 1.0f);
        const f32 v0 = g0 * (1.0f - u) + g1 * u;
        return std::clamp(v0 * 0.72f + n0 * 0.56f, -1.0f, 1.0f);
    }

    void stepCameraShake(CameraShakeComponent& shake, f32 dt) noexcept
    {
        if (!shake.enabled)
        {
            shake.currentEulerRad = { 0.0f, 0.0f, 0.0f };
            shake.currentOffset   = { 0.0f, 0.0f, 0.0f };
            return;
        }

        const f32 safeDt = (std::max)(dt, 0.0f);
        shake.trauma = std::clamp(shake.trauma - (std::max)(shake.decayRate, 0.05f) * safeDt, 0.0f, 1.0f);
        if (shake.trauma <= 1e-5f)
        {
            shake.trauma          = 0.0f;
            shake.currentEulerRad = { 0.0f, 0.0f, 0.0f };
            shake.currentOffset   = { 0.0f, 0.0f, 0.0f };
            return;
        }

        shake.clock += safeDt;
        const f32 t = shake.clock * (std::max)(shake.frequency, 0.1f);
        const f32 s = shake.trauma * shake.trauma; // quadratic trauma curve
        const u32 sd = shake.seed;

        // 2-octave smooth noise per channel for rich handheld/impact punch
        auto sample = [&](u32 ch) noexcept -> f32 {
            const f32 n1 = cameraShakeNoise1D(t + static_cast<f32>(ch) * 17.3f, sd + ch * 31u);
            const f32 n2 = cameraShakeNoise1D(t * 2.17f + static_cast<f32>(ch) * 9.1f, sd + ch * 97u + 13u);
            return std::clamp(n1 * 0.72f + n2 * 0.28f, -1.0f, 1.0f);
        };

        shake.currentEulerRad = {
            sample(0) * shake.maxPitchDeg * kDegToRad * s,
            sample(1) * shake.maxYawDeg   * kDegToRad * s,
            sample(2) * shake.maxRollDeg  * kDegToRad * s
        };
        shake.currentOffset = {
            sample(3) * shake.maxOffset * s,
            sample(4) * shake.maxOffset * s,
            sample(5) * shake.maxOffset * 0.45f * s
        };
    }

    void updateSceneCameraShakes(Scene& scene, f32 dt) noexcept
    {
        scene.registry().each<CameraShakeComponent>([&](ecs::EntityId, CameraShakeComponent& c) {
            stepCameraShake(c, dt);
        });
    }

    u32 triggerSceneCameraShake(Scene& scene, f32 trauma) noexcept
    {
        u32 count = 0;
        const f32 add = (std::max)(trauma, 0.0f);
        scene.registry().each<CameraShakeComponent>([&](ecs::EntityId, CameraShakeComponent& c) {
            if (!c.enabled) return;
            c.trauma = std::clamp(c.trauma + add, 0.0f, 1.0f);
            ++count;
        });
        return count;
    }

    void resetSceneCameraShakes(Scene& scene) noexcept
    {
        scene.registry().each<CameraShakeComponent>([&](ecs::EntityId, CameraShakeComponent& c) {
            c.trauma          = 0.0f;
            c.clock           = 0.0f;
            c.currentEulerRad = { 0.0f, 0.0f, 0.0f };
            c.currentOffset   = { 0.0f, 0.0f, 0.0f };
        });
    }

    namespace { f32 s_strength = 1.0f; }
    void setCameraShakeStrength(f32 strength) noexcept { s_strength = std::clamp(strength, 0.0f, 1.0f); }

    void applyCameraShake(const CameraShakeComponent& shake, DVec3& position, Vec3& forward, Vec3& up) noexcept
    {
        if (!shake.enabled || shake.trauma <= 1e-5f || s_strength <= 0.0f) return;
        const Vec3 f0 = forward.normalized();
        Vec3 r0 = Vec3::cross(up, f0);
        if (r0.lengthSq() < 1e-6f) r0 = { 1.0f, 0.0f, 0.0f };
        else r0 = r0.normalized();
        const Vec3 u0 = Vec3::cross(f0, r0).normalized();

        // Local translation offset
        const Vec3 dPos = r0 * shake.currentOffset.x + u0 * shake.currentOffset.y + f0 * shake.currentOffset.z;
        position += DVec3(dPos * s_strength);

        // Local yaw (around u0), pitch (around r0), roll (around f0)
        const Quat qYaw   = Quat::fromAxisAngle(u0, shake.currentEulerRad.y * s_strength);
        const Quat qPitch = Quat::fromAxisAngle(r0, shake.currentEulerRad.x * s_strength);
        const Quat qRoll  = Quat::fromAxisAngle(f0, shake.currentEulerRad.z * s_strength);
        const Quat q = (qYaw * qPitch * qRoll).normalized();
        forward = q.rotate(f0).normalized();
        up      = q.rotate(u0).normalized();
    }

    std::string checkCameraShake()
    {
        CameraShakeComponent a{}, b{};
        a.trauma = 0.90f; a.decayRate = 1.0f; a.frequency = 18.0f; a.seed = 42u;
        b = a;

        f32 maxRot = 0.0f, maxOff = 0.0f;
        for (int i = 0; i < 60; ++i)
        {
            stepCameraShake(a, 1.0f / 60.0f);
            stepCameraShake(b, 1.0f / 60.0f);
            if ((a.currentEulerRad - b.currentEulerRad).lengthSq() > 1e-10f ||
                (a.currentOffset - b.currentOffset).lengthSq() > 1e-10f)
                return "camera shake is not deterministic";
            maxRot = (std::max)(maxRot, a.currentEulerRad.length());
            maxOff = (std::max)(maxOff, a.currentOffset.length());
        }
        if (maxRot < 0.005f || maxOff < 0.005f) return "camera shake produced near-zero motion";
        if (a.trauma > 1e-4f) return std::format("camera shake failed to decay (trauma={:.4f})", a.trauma);
        if (a.currentEulerRad.length() > 1e-5f || a.currentOffset.length() > 1e-5f)
            return "camera shake offsets non-zero after full decay";

        DVec3 pos{ 0.0, 2.0, -5.0 };
        Vec3 fwd{ 0.0f, 0.0f, 1.0f }, up{ 0.0f, 1.0f, 0.0f };
        a.trauma = 0.8f;
        stepCameraShake(a, 1.0f / 60.0f);
        applyCameraShake(a, pos, fwd, up);
        if (std::abs(fwd.length() - 1.0f) > 1e-3f || std::abs(up.length() - 1.0f) > 1e-3f)
            return "applyCameraShake broke basis normalization";
        return {};
    }
}
