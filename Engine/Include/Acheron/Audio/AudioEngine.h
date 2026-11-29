#pragma once

#include <Acheron/Core/Types.h>
#include <Acheron/Math/Math.h>
#include <memory>
#include <string>
#include <vector>

namespace acheron
{
    enum class SoundEffect : u8
    {
        CollisionLight,
        CollisionHeavy,
        UiClick,
        JumpImpulse,
        ProjectileFire,
        FootstepSnow,
        FootstepStone,
        FootstepWater,
        BowRelease,
        SwordSlash,
        LeverPull,
        RelicChime,
        EnemyHit
    };

    class AudioEngine final : NonCopyable
    {
    public:
        AudioEngine();
        ~AudioEngine();

        bool initialize();
        void shutdown();

        void updateListener(const Vec3& position, const Vec3& forward, const Vec3& right) noexcept;
        void playEffect(SoundEffect fx, f32 volume = 0.5f, f32 pitch = 1.0f);
        void playEffect3D(SoundEffect fx, const Vec3& worldPos, f32 volume = 0.7f, f32 maxDist = 28.0f, f32 pitch = 1.0f);
        void playCollisionImpact(f32 impulseMagnitude);
        bool loadAndPlayWav(const std::string& filePath, f32 volume = 0.7f);

        [[nodiscard]] Vec3 listenerPosition() const noexcept { return m_listenerPos; }

        void setMasterVolume(f32 volume);
        [[nodiscard]] f32 masterVolume() const noexcept { return m_masterVolume; }
        void setMuted(bool muted);
        [[nodiscard]] bool isMuted() const noexcept { return m_muted; }
        [[nodiscard]] bool isInitialized() const noexcept { return m_initialized; }

    private:
        struct Impl;
        std::unique_ptr<Impl> m_impl;
        bool m_initialized{ false };
        bool m_muted{ false };
        f32 m_masterVolume{ 0.45f };
        Vec3 m_listenerPos{ 0.0f };
        Vec3 m_listenerFwd{ 0.0f, 0.0f, 1.0f };
        Vec3 m_listenerRight{ 1.0f, 0.0f, 0.0f };
    };
}
