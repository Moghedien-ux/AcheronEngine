#pragma once
// The mixer (T25.6): voices -> buses -> master, with filters, reverb, ducking and a limiter. It knows no threads and no sound card:
// whoever calls mix() gets the next frames, so a test can listen to every sample. Docs/Gameplay/Phase25.md, section T25.6.
#include <Acheron/Audio/Clip.h>
#include <Acheron/Math/Math.h>
#include <array>
#include <optional>
#include <unordered_map>

namespace acheron::audio
{
    inline constexpr u32 kMixRate = 48000, kMixBlock = 256, kMixChannels = 8, kMixBuses = 32;
    inline constexpr f32 kOpen = 20000.0f;  // Hz: a filter that lets everything through

    [[nodiscard]] inline f32 fromDb(f32 db) noexcept { return db <= -80.0f ? 0.0f : std::pow(10.0f, db * 0.05f); }
    [[nodiscard]] inline f32 toDb(f32 gain) noexcept { return gain <= 1e-4f ? -80.0f : 20.0f * std::log10(gain); }

    inline constexpr f32 kFlat = 2.0f;      // width of a sound that is not in the world: as it was recorded

    // What changes from frame to frame. The mixer goes there within a block or a little more, so nothing clicks.
    struct VoiceNow
    {
        f32 volume{ 1.0f };
        f32 pitch{ 1.0f };
        f32 cutoff{ kOpen };    // Hz
        f32 reverb{ 0.0f };     // how much of it goes to the reverb, with the volume at the ear of the reverb
        Vec3 from{ 0, 0, 1 };   // seen by the listener: x right, y up, z forward
        f32 width{ kFlat };     // 0 from one point, 1 from all around
    };

    struct VoiceStart
    {
        u64 id{ 0 };
        std::shared_ptr<const std::vector<i16>> samples;  // or
        std::shared_ptr<SoundStream> stream;
        u64 frames{ 0 };        // of the clip
        u32 channels{ 1 }, rate{ kMixRate }, bus{ 0 };
        bool loop{ false };
        u64 at{ 0 };            // on the clock of the mixer; 0 = now
        u64 offset{ 0 };        // the frame of the clip it begins with
        f32 fadeIn{ 0.0f };     // seconds
        f32 priority{ 1.0f };   // times its loudness, when there are too many
        VoiceNow now;
    };
    struct VoiceFade { u64 id{ 0 }, at{ 0 }; f32 to{ 0.0f }, seconds{ 0.0f }; bool ends{ false }; };  // a second volume, besides that of VoiceNow

    struct BusSetup { u32 parent{ 0 }; f32 volume{ 1.0f }, cutoff{ kOpen }; bool holds{ false }, window{ false }; };  // bus 0 is the master; parents come first; holds: once it is silent its voices stand still; window: its voices are in the loudness window
    struct DuckSetup { u32 bus{ 0 }, by{ 0 }; f32 threshold{ 0.02f }, lower{ 0.4f }, attack{ 0.08f }, release{ 0.6f }; };
    // T26.13: the loudness window, in dB. The loudest voice comes out with `loudest` at most, and all others go down with it; what lies more
    // than `range` below it goes down twice as far. Then it opens again by `recover` dB a second.
    struct WindowSetup { bool on{ false }; f32 loudest{ -8.0f }, range{ 36.0f }, recover{ 20.0f }; };
    struct ReverbSetup
    {
        f32 decay{ 1.5f };      // seconds until it is 60 dB lower
        f32 delay{ 0.02f };     // seconds until it begins
        f32 bright{ 6000.0f };  // Hz: higher tones die earlier
        f32 early{ 0.5f };      // the first echoes
        f32 volume{ 0.0f };
    };

    struct MixCommands
    {
        std::vector<VoiceStart> start;
        std::vector<std::pair<u64, VoiceNow>> now;
        std::vector<VoiceFade> fade;
        std::optional<std::vector<BusSetup>> buses;
        std::optional<std::vector<DuckSetup>> ducks;
        std::optional<ReverbSetup> reverb;
        std::optional<WindowSetup> window;
        std::optional<bool> headphones, paused;
        bool stopAll{ false };
        [[nodiscard]] bool empty() const noexcept { return start.empty() && now.empty() && fade.empty() && !buses && !ducks && !reverb && !window && !headphones && !paused && !stopAll; }
        void append(MixCommands&& later);
    };

    struct MixStatus
    {
        u64 clock{ 0 };                     // frames
        std::vector<u64> ended;             // voices that are gone since the last look
        std::array<f32, kMixBuses> peak{};  // highest since the last look
        std::array<f32, kMixBuses> duck{};  // 1 = not lowered
        f32 limiter{ 1.0f };                // lowest since the last look
        f32 loudest{ -80.0f }, pushed{ 0.0f };  // dB: of the loudness window; how far everything is lowered now
        u32 voices{ 0 }, heard{ 0 }, late{ 0 };  // late: a stream had nothing to give
        f64 load{ 0.0 };                    // share of the time there was
    };

    class Mixer : NonCopyable
    {
    public:
        // Where the speakers stand, in degrees to the right; NaN: one that gets nothing (the subwoofer). Two = stereo.
        explicit Mixer(std::vector<f32> speakers = { -30.0f, 30.0f });
        ~Mixer();
        void apply(MixCommands&& c);
        // `frames` a multiple of kMixBlock, `out` interleaved. Without `out` time goes on and nothing is worked out.
        void mix(f32* out, u32 frames);
        void look(MixStatus& out);  // adds what is new to it
        [[nodiscard]] u32 channels() const noexcept { return static_cast<u32>(m_speakers.size()); }
        [[nodiscard]] u64 clock() const noexcept { return m_clock; }
        bool readsItself{ false };  // streams are read in mix(); otherwise somebody else pumps them
        u32 mostHeard{ 64 };

    private:
        struct Voice;
        struct Reverb;
        struct Bus
        {
            BusSetup setup;
            bool held{ false };
            f32 volume{ 1.0f }, cutoff{ kOpen }, duck{ 1.0f }, whole{ 1.0f };  // whole: down to the master, of the last block
            std::array<Vec2, kMixChannels> filter{};
            std::array<std::array<f32, kMixBlock>, kMixChannels> sound{};
        };
        void block(f32* out);
        void windowed();
        bool advance(Voice& v, f32* left, f32* right, bool silent);  // false: it is over
        void gains(const VoiceNow& n, u32 channels, f32 (&out)[2][kMixChannels]) const;

        std::vector<f32> m_speakers;
        std::vector<std::pair<f32, u32>> m_ring;  // speakers by angle
        std::vector<std::unique_ptr<Voice>> m_voices;
        std::unordered_map<u64, Voice*> m_byId;
        std::vector<Voice*> m_heard;
        std::vector<std::unique_ptr<Bus>> m_buses;
        std::vector<DuckSetup> m_ducks;
        std::unique_ptr<Reverb> m_reverb;
        std::array<std::array<f32, kMixBlock>, kMixChannels> m_waiting{};  // the limiter looks one block ahead
        f32 m_waitingPeak{ 0.0f }, m_limit{ 1.0f };
        WindowSetup m_window;
        f32 m_loudest{ -80.0f };  // dB
        u64 m_clock{ 0 };
        bool m_headphones{ false }, m_paused{ false };
        MixStatus m_status;
    };

    [[nodiscard]] std::string checkMixer(std::string& report);  // self-test, empty = passed
}
