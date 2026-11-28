#pragma once

#include <Acheron/Core/Types.h>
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
        ProjectileFire
    };

    class AudioEngine final : NonCopyable
    {
    public:
        AudioEngine();
        ~AudioEngine();

        bool initialize();
        void shutdown();

        void playEffect(SoundEffect fx, f32 volume = 0.5f, f32 pitch = 1.0f);
        void playCollisionImpact(f32 impulseMagnitude);
        bool loadAndPlayWav(const std::string& filePath, f32 volume = 0.7f);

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
    };
}
