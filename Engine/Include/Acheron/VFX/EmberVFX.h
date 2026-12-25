#pragma once

#include <Acheron/Core/Types.h>
#include <Acheron/Math/Math.h>
#include <vector>

namespace acheron
{
    class Scene;

    enum class EmberPreset : u8
    {
        Campfire = 0,
        ArcaneSparks,
        AetherMist,
        GoldenMotes,
        DashShockwave,
        Snowfall,
        FloatingPetals
    };

    struct EmberParticle
    {
        Vec3 position{ 0.0f };
        Vec3 velocity{ 0.0f };
        f32 age{ 0.0f };
        f32 lifetime{ 1.0f };
        f32 sizeStart{ 0.25f };
        f32 sizeEnd{ 0.02f };
        f32 rotation{ 0.0f };
        f32 rotSpeed{ 0.0f };
    };

    struct alignas(16) GpuParticleInstance
    {
        Vec4 posAndSize;     // xyz: worldPos, w: radius
        Vec4 color;          // rgba: linear HDR color + opacity
        Vec4 rotAndShape;    // x: rotation, y: softness (0=spark, 1=soft puff), z: stretch, w: pad
    };

    struct EmberEmitterSettings
    {
        EmberPreset preset{ EmberPreset::Campfire };
        bool enabled{ true };
        bool additiveBlend{ true };
        f32 emitRate{ 36.0f };          // particles per second
        u32 maxParticles{ 220 };
        Vec3 localOffset{ 0.0f };
        f32 spawnRadius{ 0.35f };
        Vec3 baseVelocity{ 0.0f, 2.2f, 0.0f };
        f32 speedJitter{ 0.9f };
        f32 spreadAngleDeg{ 26.0f };
        Vec3 gravity{ 0.0f, 0.6f, 0.0f };
        f32 drag{ 0.45f };
        f32 turbulence{ 1.1f };
        f32 lifeMin{ 0.55f };
        f32 lifeMax{ 1.25f };
        f32 sizeStart{ 0.34f };
        f32 sizeEnd{ 0.05f };
        f32 softness{ 0.35f };          // 0 = crisp spark, 1 = soft mist
        f32 hdrBoost{ 3.8f };
        Vec4 colorStart{ 1.0f, 0.72f, 0.18f, 0.95f };
        Vec4 colorEnd{ 0.95f, 0.16f, 0.04f, 0.0f };

        static EmberEmitterSettings fromPreset(EmberPreset preset) noexcept;
    };

    class EmberVFXSystem final
    {
    public:
        static void update(Scene& scene, f32 dt, f32 elapsedTime);

        // T6.2: reset the emitter RNG so --deterministic runs are reproducible.
        static void seedRng(u32 seed) noexcept;

        static void gatherGpuInstances(
            const Scene& scene,
            std::vector<GpuParticleInstance>& outAdditive,
            std::vector<GpuParticleInstance>& outAlpha);

        static void triggerWorldBurst(
            Scene& scene,
            const Vec3& worldPos,
            EmberPreset preset,
            u32 count = 42);
    };
}
