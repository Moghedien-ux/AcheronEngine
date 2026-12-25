#include <Acheron/VFX/EmberVFX.h>
#include <Acheron/ECS/Components.h>
#include <Acheron/Scene/Scene.h>
#include <algorithm>
#include <cmath>

namespace acheron
{
    namespace
    {
        u32 gRngState = 0x9E3779B9u;

        f32 rand01() noexcept
        {
            gRngState ^= gRngState << 13;
            gRngState ^= gRngState >> 17;
            gRngState ^= gRngState << 5;
            return static_cast<f32>(gRngState & 0x00FFFFFFu) / static_cast<f32>(0x01000000u);
        }

        f32 randRange(f32 lo, f32 hi) noexcept
        {
            return lo + (hi - lo) * rand01();
        }

        Vec3 randUnitSphere() noexcept
        {
            const f32 z = randRange(-1.0f, 1.0f);
            const f32 a = randRange(0.0f, kTwoPi);
            const f32 r = std::sqrt((std::max)(0.0f, 1.0f - z * z));
            return { r * std::cos(a), z, r * std::sin(a) };
        }
    }

    EmberEmitterSettings EmberEmitterSettings::fromPreset(EmberPreset preset) noexcept
    {
        EmberEmitterSettings s{};
        s.preset = preset;
        switch (preset)
        {
            case EmberPreset::Campfire:
                s.additiveBlend  = true;
                s.emitRate       = 48.0f;
                s.maxParticles   = 180;
                s.spawnRadius    = 0.36f;
                s.baseVelocity   = { 0.0f, 2.3f, 0.0f };
                s.speedJitter    = 0.85f;
                s.spreadAngleDeg = 22.0f;
                s.gravity        = { 0.0f, 0.9f, 0.0f };
                s.drag           = 0.55f;
                s.turbulence     = 1.4f;
                s.lifeMin        = 0.45f; s.lifeMax = 1.10f;
                s.sizeStart      = 0.36f; s.sizeEnd = 0.04f;
                s.softness       = 0.38f;
                s.hdrBoost       = 4.2f;
                s.colorStart     = { 1.00f, 0.78f, 0.22f, 0.95f };
                s.colorEnd       = { 0.95f, 0.14f, 0.02f, 0.00f };
                break;

            case EmberPreset::ArcaneSparks:
                s.additiveBlend  = true;
                s.emitRate       = 36.0f;
                s.maxParticles   = 160;
                s.spawnRadius    = 0.55f;
                s.baseVelocity   = { 0.0f, 1.4f, 0.0f };
                s.speedJitter    = 1.2f;
                s.spreadAngleDeg = 65.0f;
                s.gravity        = { 0.0f, 0.4f, 0.0f };
                s.drag           = 0.35f;
                s.turbulence     = 2.1f;
                s.lifeMin        = 0.7f; s.lifeMax = 1.6f;
                s.sizeStart      = 0.14f; s.sizeEnd = 0.02f;
                s.softness       = 0.12f;
                s.hdrBoost       = 5.5f;
                s.colorStart     = { 0.22f, 0.94f, 1.00f, 1.00f };
                s.colorEnd       = { 0.16f, 0.38f, 1.00f, 0.00f };
                break;

            case EmberPreset::AetherMist:
                s.additiveBlend  = false;
                s.emitRate       = 14.0f;
                s.maxParticles   = 90;
                s.spawnRadius    = 2.6f;
                s.baseVelocity   = { 0.25f, 0.35f, 0.10f };
                s.speedJitter    = 0.25f;
                s.spreadAngleDeg = 45.0f;
                s.gravity        = { 0.0f, 0.05f, 0.0f };
                s.drag           = 0.25f;
                s.turbulence     = 0.55f;
                s.lifeMin        = 2.6f; s.lifeMax = 4.8f;
                s.sizeStart      = 0.95f; s.sizeEnd = 2.10f;
                s.softness       = 0.95f;
                s.hdrBoost       = 1.1f;
                s.colorStart     = { 0.65f, 0.84f, 0.95f, 0.22f };
                s.colorEnd       = { 0.75f, 0.88f, 0.96f, 0.00f };
                break;

            case EmberPreset::GoldenMotes:
                s.additiveBlend  = true;
                s.emitRate       = 22.0f;
                s.maxParticles   = 140;
                s.spawnRadius    = 8.5f;
                s.baseVelocity   = { 0.18f, 0.32f, 0.12f };
                s.speedJitter    = 0.35f;
                s.spreadAngleDeg = 90.0f;
                s.gravity        = { 0.0f, 0.02f, 0.0f };
                s.drag           = 0.18f;
                s.turbulence     = 0.9f;
                s.lifeMin        = 2.2f; s.lifeMax = 4.6f;
                s.sizeStart      = 0.09f; s.sizeEnd = 0.04f;
                s.softness       = 0.20f;
                s.hdrBoost       = 3.4f;
                s.colorStart     = { 1.00f, 0.86f, 0.42f, 0.85f };
                s.colorEnd       = { 1.00f, 0.65f, 0.22f, 0.00f };
                break;

            case EmberPreset::DashShockwave:
                s.additiveBlend  = true;
                s.emitRate       = 0.0f; // Burst-only
                s.maxParticles   = 120;
                s.spawnRadius    = 0.25f;
                s.baseVelocity   = { 0.0f, 1.5f, 0.0f };
                s.speedJitter    = 4.8f;
                s.spreadAngleDeg = 180.0f;
                s.gravity        = { 0.0f, -3.5f, 0.0f };
                s.drag           = 1.6f;
                s.turbulence     = 1.5f;
                s.lifeMin        = 0.25f; s.lifeMax = 0.65f;
                s.sizeStart      = 0.22f; s.sizeEnd = 0.02f;
                s.softness       = 0.15f;
                s.hdrBoost       = 6.0f;
                s.colorStart     = { 0.35f, 0.96f, 1.00f, 1.00f };
                s.colorEnd       = { 1.00f, 0.56f, 0.14f, 0.00f };
                break;

            case EmberPreset::Snowfall:
                s.additiveBlend  = false;
                s.emitRate       = 45.0f;
                s.maxParticles   = 260;
                s.spawnRadius    = 14.0f;
                s.baseVelocity   = { 0.4f, -1.8f, 0.2f };
                s.speedJitter    = 0.4f;
                s.spreadAngleDeg = 20.0f;
                s.gravity        = { 0.0f, -0.2f, 0.0f };
                s.drag           = 0.2f;
                s.turbulence     = 1.2f;
                s.lifeMin        = 3.0f; s.lifeMax = 5.5f;
                s.sizeStart      = 0.08f; s.sizeEnd = 0.06f;
                s.softness       = 0.55f;
                s.hdrBoost       = 1.3f;
                s.colorStart     = { 0.92f, 0.96f, 1.00f, 0.85f };
                s.colorEnd       = { 0.92f, 0.96f, 1.00f, 0.00f };
                break;

            case EmberPreset::FloatingPetals:
                s.additiveBlend  = false;
                s.emitRate       = 22.0f;
                s.maxParticles   = 150;
                s.spawnRadius    = 7.5f;
                s.baseVelocity   = { 0.48f, -0.38f, 0.22f };
                s.speedJitter    = 0.25f;
                s.spreadAngleDeg = 38.0f;
                s.gravity        = { 0.06f, -0.12f, 0.03f };
                s.drag           = 0.32f;
                s.turbulence     = 1.55f;
                s.lifeMin        = 4.2f; s.lifeMax = 7.4f;
                s.sizeStart      = 0.075f; s.sizeEnd = 0.055f;
                s.softness       = 0.10f;
                s.hdrBoost       = 0.92f; // Stays crisp sakura pink below bloom threshold!
                s.colorStart     = { 1.00f, 0.56f, 0.70f, 0.96f };
                s.colorEnd       = { 0.96f, 0.40f, 0.56f, 0.00f };
                break;
        }
        return s;
    }

    namespace
    {
        void spawnParticle(ecs::EmberEmitterComponent& comp, const Vec3& emitterOrigin)
        {
            const auto& s = comp.settings;
            if (comp.particles.size() >= s.maxParticles) return;

            EmberParticle p{};
            const Vec3 randOff = randUnitSphere() * (s.spawnRadius * std::cbrt(rand01()));
            p.position = emitterOrigin + s.localOffset + randOff;

            const f32 coneRad = s.spreadAngleDeg * kDegToRad;
            Vec3 baseDir = (s.baseVelocity.lengthSq() > 1e-5f) ? s.baseVelocity.normalized() : Vec3::unitY();
            const f32 baseSpd = s.baseVelocity.length() + randRange(-s.speedJitter * 0.5f, s.speedJitter);

            const Vec3 jitter = randUnitSphere() * std::sin((std::min)(coneRad, kHalfPi));
            const Vec3 finalDir = (baseDir + jitter).normalized();
            p.velocity  = finalDir * (std::max)(0.05f, baseSpd);
            p.age       = 0.0f;
            p.lifetime  = randRange((std::max)(0.05f, s.lifeMin), (std::max)(s.lifeMin + 0.05f, s.lifeMax));
            p.sizeStart = s.sizeStart * randRange(0.75f, 1.25f);
            p.sizeEnd   = s.sizeEnd;
            p.rotation  = randRange(0.0f, kTwoPi);
            p.rotSpeed  = randRange(-2.5f, 2.5f);
            comp.particles.push_back(p);
        }
    }

    void EmberVFXSystem::seedRng(u32 seed) noexcept
    {
        gRngState = seed != 0u ? seed : 0x9E3779B9u;
    }

    void EmberVFXSystem::update(Scene& scene, f32 dt, f32 elapsedTime)
    {
        const f32 clampedDt = std::clamp(dt, 0.0f, 0.05f);
        auto& reg = scene.registry();

        reg.each<ecs::EmberEmitterComponent>([&](ecs::EntityId e, ecs::EmberEmitterComponent& comp) {
            if (!comp.settings.enabled) return;
            const auto* tf = reg.tryGet<ecs::TransformComponent>(e);
            const Vec3 origin = tf ? tf->worldPosition : Vec3::zero();

            // Continuous emission
            if (comp.settings.emitRate > 0.001f)
            {
                comp.emitAccumulator += comp.settings.emitRate * clampedDt;
                u32 toSpawn = static_cast<u32>(comp.emitAccumulator);
                comp.emitAccumulator -= static_cast<f32>(toSpawn);
                toSpawn = (std::min)(toSpawn, 16u);
                for (u32 i = 0; i < toSpawn; ++i) spawnParticle(comp, origin);
            }

            // Queued bursts
            while (comp.pendingBurstCount > 0 && comp.particles.size() < comp.settings.maxParticles)
            {
                spawnParticle(comp, origin);
                --comp.pendingBurstCount;
            }
            comp.pendingBurstCount = 0;

            // Integrate particles
            const f32 dragMul = std::exp(-comp.settings.drag * clampedDt);
            for (usize i = 0; i < comp.particles.size(); )
            {
                auto& p = comp.particles[i];
                p.age += clampedDt;
                if (p.age >= p.lifetime)
                {
                    comp.particles[i] = comp.particles.back();
                    comp.particles.pop_back();
                    continue;
                }

                // Curl-like smooth trigonometric turbulence
                if (comp.settings.turbulence > 0.001f)
                {
                    const f32 freq = 1.6f;
                    const Vec3 curl{
                        std::sin(p.position.y * freq + elapsedTime * 2.4f),
                        std::cos(p.position.x * freq + elapsedTime * 1.9f) * 0.45f,
                        std::cos(p.position.z * freq - elapsedTime * 2.1f)
                    };
                    p.velocity += curl * (comp.settings.turbulence * clampedDt);
                }

                p.velocity += comp.settings.gravity * clampedDt;
                p.velocity *= dragMul;
                p.position += p.velocity * clampedDt;
                p.rotation += p.rotSpeed * clampedDt;
                ++i;
            }
        });
    }

    void EmberVFXSystem::gatherGpuInstances(
        const Scene& scene,
        std::vector<GpuParticleInstance>& outAdditive,
        std::vector<GpuParticleInstance>& outAlpha)
    {
        outAdditive.clear();
        outAlpha.clear();
        const auto& reg = scene.registry();

        reg.each<ecs::EmberEmitterComponent>([&](ecs::EntityId, const ecs::EmberEmitterComponent& comp) {
            if (!comp.settings.enabled || comp.particles.empty()) return;
            auto& dst = comp.settings.additiveBlend ? outAdditive : outAlpha;
            const auto& s = comp.settings;
            for (const auto& p : comp.particles)
            {
                const f32 t = std::clamp(p.age / (std::max)(0.01f, p.lifetime), 0.0f, 1.0f);
                // Quick fade-in, smooth fade-out
                const f32 fadeIn = std::clamp(t * 7.0f, 0.0f, 1.0f);
                const Vec4 col{
                    (s.colorStart.x + (s.colorEnd.x - s.colorStart.x) * t) * s.hdrBoost,
                    (s.colorStart.y + (s.colorEnd.y - s.colorStart.y) * t) * s.hdrBoost,
                    (s.colorStart.z + (s.colorEnd.z - s.colorStart.z) * t) * s.hdrBoost,
                    (s.colorStart.w + (s.colorEnd.w - s.colorStart.w) * t) * fadeIn
                };
                const f32 radius = p.sizeStart + (p.sizeEnd - p.sizeStart) * t;
                dst.push_back(GpuParticleInstance{
                    .posAndSize  = { p.position.x, p.position.y, p.position.z, radius },
                    .color       = col,
                    .rotAndShape = { p.rotation, s.softness, 1.0f, 0.0f }
                });
            }
        });
    }

    void EmberVFXSystem::triggerWorldBurst(Scene& scene, const Vec3& worldPos, EmberPreset preset, u32 count)
    {
        auto& reg = scene.registry();
        // Reuse or create a dedicated transient burst emitter entity
        ecs::EntityId burstEnt = ecs::kNullEntity;
        reg.each<ecs::TagComponent>([&](ecs::EntityId e, const ecs::TagComponent& tag) {
            if (tag.name == "_VFX_BurstPool") burstEnt = e;
        });
        if (!burstEnt.isValid())
        {
            burstEnt = scene.createEntity("_VFX_BurstPool");
            auto& em = reg.emplace<ecs::EmberEmitterComponent>(burstEnt);
            em.settings = EmberEmitterSettings::fromPreset(preset);
            em.settings.emitRate = 0.0f;
            em.settings.maxParticles = 320;
        }
        if (auto* tf = reg.tryGet<ecs::TransformComponent>(burstEnt))
        {
            tf->position = worldPos;
            tf->worldPosition = worldPos;
        }
        if (auto* em = reg.tryGet<ecs::EmberEmitterComponent>(burstEnt))
        {
            em->settings = EmberEmitterSettings::fromPreset(preset);
            em->settings.emitRate = 0.0f;
            em->settings.maxParticles = 320;
            em->pendingBurstCount += count;
        }
    }
}
