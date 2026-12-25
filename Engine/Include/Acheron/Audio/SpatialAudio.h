#pragma once
// The sound of a running game (T25.6): which sounds play, where, how loud; music that follows the state of the game; zones; steps;
// things that hit each other. It tells the mixer (Mixer.h) once per frame; the mixer runs on its own thread and XAudio2 plays what
// comes out. Without a sound card, or muted, everything goes on the same way and nothing is heard. Docs/Gameplay/Phase25.md, T25.6.
#include <Acheron/Audio/Mixer.h>
#include <Acheron/Audio/Sounds.h>
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/World/Scene.h>
#include <functional>
#include <memory>
#include <span>
#include <string>

namespace acheron::physics { struct CollisionEvent; }

namespace acheron::audio
{
    struct BuiltinAudioIds
    {
        u64 campfire{ 0 };
        u64 chime{ 0 };
        u64 footstep{ 0 };
        u64 impact{ 0 };
        u64 wind{ 0 };
        u64 engine{ 0 };  // T25.2: at 3000 turns a minute; pitch = rpm / 3000
        u64 rain{ 0 }, gale{ 0 }, thunder{ 0 };  // T26.1: loops of rain and strong wind; one thunder clap from close by
    };

    BuiltinAudioIds registerBuiltinAudio(content::AssetDatabase& assets);

    struct SpatialAudioStats
    {
        bool hardwareReady{ false };
        u32 activeVoices{ 0 };      // sounds that play
        u32 occludedSources{ 0 };
        f32 masterVolume{ 1.0f };
        u32 heard{ 0 }, late{ 0 };  // voices that are mixed; times a stream was too slow
        u32 steps{ 0 }, hits{ 0 };  // since play began
        f64 milliseconds{ 0.0 };    // of update()
        f64 total{ 0.0 }, longest{ 0.0 };  // of all, and of one
        u32 frames{ 0 }, mostVoices{ 0 }, sounds{ 0 };
        f64 load{ 0.0 };            // share of its time the mixer needs
        std::array<f32, kMixBuses> peak{}, duck{};
        f32 loudest{ -80.0f }, pushed{ 0.0f }, mostPushed{ 0.0f };  // dB (T26.13)
        ReverbSetup reverb;
    };

    struct SoundCall
    {
        u64 sound{ 0 };             // a sound, or a file
        Vec3 at{};
        ecs::EntityId entity{ ecs::kNullEntity };  // it goes with this one
        f32 volume{ 1.0f }, pitch{ 1.0f };
        std::vector<std::pair<std::string, std::string>> words;  // "ground" = "Wood"
        std::vector<std::pair<std::string, f32>> numbers;        // "speed" = 4
        bool voice{ false };        // T26.7: what the entity says; a sound with a subtitle, or for the bus "Voice", is one anyway
        ecs::EntityId to{ ecs::kNullEntity };  // whom it speaks to
        bool preview{ false };      // of the editor: also while the game does not run
        bool flat{ false };         // T26.9: from no place, as the sound of a film on the whole screen
        bool always{ false };       // T26.9: also where nobody hears it yet: a listener may come nearer
    };

    class SpatialAudio : NonCopyable
    {
    public:
        SpatialAudio();
        ~SpatialAudio();

        void beginPlay(world::Scene& scene, const content::AssetDatabase& assets);
        void stopAll();

        // Once per frame. `frozen`: the game stands still behind its menu; the snapshot "Paused" of the mixer is on.
        // T25.7: several players at one screen. Each sound is heard by the ear nearest to it. For the next update().
        struct Ear { Vec3 at{}, forward{ 0, 0, 1 }, up{ 0, 1, 0 }; ecs::EntityId on{ ecs::kNullEntity }; };
        void moreEars(std::span<const Ear> ears);

        void update(world::Scene& scene, const content::AssetDatabase& assets, f32 dt,
                    const Vec3& listenerPos, const Vec3& listenerForward, const Vec3& listenerUp, bool isPlaying, bool frozen = false);

        u64 play(const content::AssetDatabase& assets, const SoundCall& call);  // 0: it is not heard
        void stop(u64 playing, f32 seconds = -1.0f);                           // < 0: as the sound says
        [[nodiscard]] bool isPlaying(u64 playing) const;
        void setPlace(u64 playing, const Vec3& at);
        void setNumber(u64 playing, std::string_view name, f32 value);
        void playOneShot(const content::AssetDatabase& assets, u64 clipId, const Vec3& worldPos, f32 volume = 0.8f, f32 pitch = 1.0f);
        void collided(const world::Scene& scene, const content::AssetDatabase& assets, std::span<const physics::CollisionEvent> events);

        void playMusic(const content::AssetDatabase& assets, u64 music, std::string state = {}, bool preview = false);
        void setMusicState(const content::AssetDatabase& assets, const std::string& state);
        void stopMusic(f32 seconds = 2.0f);
        [[nodiscard]] const std::string& musicState() const noexcept;
        [[nodiscard]] u64 music() const noexcept;
        [[nodiscard]] f64 musicSeconds() const noexcept;           // since the state began
        std::function<bool(const std::string&)> fact;              // is it true? For the states of music

        void setSnapshot(const std::string& name, bool on, f32 seconds = -1.0f);
        void setBusVolume(const std::string& bus, f32 volume);     // the player's: 0..1, times what the mixer says
        [[nodiscard]] f32 busVolume(const std::string& bus) const;
        void setHeadphones(bool on);
        struct Said { u64 playing{ 0 }; std::string speaker, text; f32 seconds{ 0.0f }; };
        [[nodiscard]] std::vector<Said> takeSaid();                // T25.10: what began to be said since the last call

        void setMuted(bool muted) noexcept { m_muted = muted; }
        bool window{ true };                                      // T26.13: --no-loudness-window. The mixer says how
        void setSilent(bool silent) noexcept { m_silent = silent; }  // for tests: the sound card works, and nothing is heard
        [[nodiscard]] bool isMuted() const noexcept { return m_muted; }
        // From now on what would be heard is worked out frame by frame and written there when this ends. For tests and films.
        void record(const std::string& wavFile);
        [[nodiscard]] const std::vector<i16>& recorded() const noexcept;
        [[nodiscard]] const SpatialAudioStats& stats() const noexcept { return m_stats; }
        [[nodiscard]] std::string report() const;  // for the summary of a run; empty: nothing was heard

    private:
        struct Impl;
        std::unique_ptr<Impl> m_impl;
        SpatialAudioStats m_stats{};
        bool m_muted{ false }, m_silent{ false };
    };

    // What an entity is made of, or the ground at a place: "Wood", "Grass", "Water"; empty if nobody says.
    [[nodiscard]] std::string materialOf(const world::Scene& scene, ecs::EntityId e);
    [[nodiscard]] ReverbSetup reverbOf(const world::SoundZoneComponent& zone);

    [[nodiscard]] std::string checkSpatialAudio(content::AssetDatabase& assets, std::string& report);  // self-test, empty = passed
}
