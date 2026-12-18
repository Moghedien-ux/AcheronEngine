#include <Acheron/World/WaterSystem.h>
#include <Acheron/ECS/Components.h>
#include <algorithm>
#include <array>
#include <cmath>

namespace acheron
{
    namespace
    {
        struct WaveOctaveCpu
        {
            f32 dx;
            f32 dz;
            f32 freq;
            f32 speed;
            f32 ampMul;
        };

        // Must stay synchronized with kWaves[8] in Shaders/OceanWater.hlsl!
        constexpr std::array<WaveOctaveCpu, 8> kOceanWaves = { {
            {  0.86f,  0.51f, 0.22f, 1.45f, 0.42f },
            {  0.54f, -0.84f, 0.34f, 1.85f, 0.28f },
            { -0.62f,  0.78f, 0.49f, 2.25f, 0.19f },
            {  0.94f, -0.34f, 0.72f, 2.75f, 0.12f },
            { -0.32f, -0.95f, 1.05f, 3.30f, 0.08f },
            {  0.24f,  0.97f, 1.48f, 3.85f, 0.05f },
            { -0.91f,  0.41f, 2.05f, 4.40f, 0.03f },
            {  0.72f,  0.69f, 2.75f, 5.10f, 0.02f }
        } };
    }

    f32 WaterSystem::sampleWaveHeight(
        f32 worldX,
        f32 worldZ,
        const EnvironmentSettings& env,
        f32 elapsedTime) noexcept
    {
        const f32 amp = (std::max)(env.oceanWaveAmplitude, 0.04f);
        f32 h = env.waterLevel;
        for (const auto& w : kOceanWaves)
        {
            const f32 phase = (w.dx * worldX + w.dz * worldZ) * w.freq + elapsedTime * w.speed;
            h += std::sin(phase) * (amp * w.ampMul);
        }
        return h;
    }

    Vec3 WaterSystem::sampleWaveNormal(
        f32 worldX,
        f32 worldZ,
        const EnvironmentSettings& env,
        f32 elapsedTime) noexcept
    {
        const f32 amp = (std::max)(env.oceanWaveAmplitude, 0.04f);
        const f32 chp = std::clamp(env.oceanWaveChoppiness, 0.0f, 1.0f);
        Vec3 n{ 0.0f, 1.0f, 0.0f };
        for (const auto& w : kOceanWaves)
        {
            const f32 a = amp * w.ampMul;
            const f32 wa = w.freq * a;
            const f32 q = chp / (std::max)(wa * 4.2f, 1.0f);
            const f32 phase = (w.dx * worldX + w.dz * worldZ) * w.freq + elapsedTime * w.speed;
            const f32 s = std::sin(phase);
            const f32 c = std::cos(phase);
            n.x -= w.dx * wa * c;
            n.z -= w.dz * wa * c;
            n.y -= q * wa * s * 0.45f;
        }
        return n.normalized();
    }

    u32 WaterSystem::updateBuoyancy(Scene& scene, f32 dt, f32 elapsedTime)
    {
        if (dt <= 0.0f) return 0u;
        const auto& env = scene.environment();
        auto& reg = scene.registry();
        u32 submergedCount = 0u;

        reg.each<ecs::TransformComponent, ecs::BuoyancyComponent, ecs::RigidBodyComponent>(
            [&](ecs::EntityId e, const ecs::TransformComponent& tr, const ecs::BuoyancyComponent& bc, ecs::RigidBodyComponent& rb) {
                if (!bc.enabled || rb.type != ecs::BodyType::Dynamic) return;
                const auto* tag = reg.tryGet<ecs::TagComponent>(e);
                if (tag && !tag->active) return;

                Vec3 halfExt{ 0.65f, 0.50f, 0.85f };
                if (const auto* col = reg.tryGet<ecs::ColliderComponent>(e))
                {
                    if (col->shape == ecs::ColliderShape::Sphere)
                    {
                        const f32 r = col->radius * (std::max)({ std::abs(tr.worldScale.x), std::abs(tr.worldScale.y), std::abs(tr.worldScale.z) });
                        halfExt = Vec3(r, r, r);
                    }
                    else
                    {
                        halfExt = Vec3(
                            col->halfExtents.x * std::abs(tr.worldScale.x),
                            col->halfExtents.y * std::abs(tr.worldScale.y),
                            col->halfExtents.z * std::abs(tr.worldScale.z));
                    }
                }
                halfExt.x = (std::max)(halfExt.x, 0.25f);
                halfExt.y = (std::max)(halfExt.y, 0.20f);
                halfExt.z = (std::max)(halfExt.z, 0.25f);

                const std::array<Vec3, 4> localPontoons = { {
                    { -halfExt.x * 0.68f, -halfExt.y * 0.45f, -halfExt.z * 0.68f },
                    {  halfExt.x * 0.68f, -halfExt.y * 0.45f, -halfExt.z * 0.68f },
                    { -halfExt.x * 0.68f, -halfExt.y * 0.45f,  halfExt.z * 0.68f },
                    {  halfExt.x * 0.68f, -halfExt.y * 0.45f,  halfExt.z * 0.68f }
                } };

                f32 avgSubmerged = 0.0f;
                Vec3 totalForce = Vec3::zero();
                Vec3 totalTorque = Vec3::zero();
                Vec3 waveNormAccum = Vec3::zero();

                for (const Vec3& lp : localPontoons)
                {
                    const Vec3 arm = tr.worldRotation.rotate(lp);
                    const Vec3 wp  = tr.worldPosition + arm;
                    const f32 waveY = sampleWaveHeight(wp.x, wp.z, env, elapsedTime);
                    const f32 depth = waveY - (wp.y + bc.submergeOffset);
                    if (depth > 0.0f)
                    {
                        const f32 subFrac = std::clamp(depth / (halfExt.y * 1.4f), 0.0f, 1.35f);
                        avgSubmerged += 0.25f * subFrac;

                        const f32 pontoonForce = rb.mass * bc.buoyancyForce * 0.25f * subFrac;
                        const Vec3 fVec{ 0.0f, pontoonForce, 0.0f };
                        totalForce += fVec;
                        totalTorque += Vec3::cross(arm, fVec);
                        waveNormAccum += sampleWaveNormal(wp.x, wp.z, env, elapsedTime) * 0.25f;
                    }
                }

                if (avgSubmerged > 0.001f)
                {
                    ++submergedCount;
                    rb.applyForce(totalForce);

                    // Hydrodynamic righting & wave-slope tilt torque
                    if (!rb.freezeRotation)
                    {
                        const Vec3 upWorld = tr.worldRotation.rotate(Vec3::unitY());
                        const Vec3 wNorm = (waveNormAccum.lengthSq() > 1e-4f) ? waveNormAccum.normalized() : Vec3::unitY();
                        const Vec3 targetUp = Vec3::lerp(Vec3::unitY(), wNorm, std::clamp(bc.waveTiltStrength, 0.0f, 1.0f)).normalized();
                        const Vec3 rightingTorque = Vec3::cross(upWorld, targetUp) * (rb.mass * 14.0f * (std::min)(avgSubmerged, 1.0f));
                        rb.torqueAccum += totalTorque * 0.35f + rightingTorque;
                    }

                    // Smooth water drag proportional to submerged fraction
                    const f32 linDamp = std::exp(-bc.waterLinearDrag * (std::min)(avgSubmerged, 1.0f) * dt);
                    const f32 angDamp = std::exp(-bc.waterAngularDrag * (std::min)(avgSubmerged, 1.0f) * dt);
                    rb.velocity *= linDamp;
                    rb.angularVelocity *= angDamp;
                }
            });

        return submergedCount;
    }
}
