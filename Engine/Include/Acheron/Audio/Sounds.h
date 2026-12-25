#pragma once
// What designers make of sound files (T25.6): sounds (.achsound), music (.achmusic) and the mixer of the project (.achmix).
// Volumes are in dB: 0 = as recorded, -6 half of it, -80 nothing. Docs/Gameplay/Phase25.md, section T25.6.
#include <Acheron/Core/Types.h>
#include <Acheron/Math/Math.h>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace acheron::content { class AssetDatabase; }

namespace acheron::audio
{
    inline constexpr std::string_view kSoundExtension = ".achsound", kMusicExtension = ".achmusic", kMixExtension = ".achmix";
    inline constexpr const char* kProjectMix = "Content/Audio/Mixer.achmix";

    // ---- a sound: layers that play together, each picks one of its files ----
    struct SoundFile { std::string path; f32 volume{ 0.0f }, weight{ 1.0f }; };
    struct SoundCase { std::string when; std::vector<SoundFile> files; };  // `when`: the word it is for; empty: for all others
    enum class SoundOrder : i32 { NoRepeat, Random, InOrder };
    enum class CurveTarget : i32 { Volume, Pitch, Cutoff };                // dB, half tones, Hz
    struct SoundCurve { std::string by; CurveTarget to{ CurveTarget::Volume }; std::vector<Vec2> points; [[nodiscard]] f32 at(f32 x) const; };
    struct SoundLayer
    {
        std::string name{ "Layer" };
        bool on{ true };
        std::string by;                                // a word that somebody gives: "ground" = "Wood" plays the case Wood
        SoundOrder order{ SoundOrder::NoRepeat };
        f32 volumeLow{ 0.0f }, volumeHigh{ 0.0f };     // dB, by chance between
        f32 pitchLow{ 0.0f }, pitchHigh{ 0.0f };       // half tones
        f32 delayLow{ 0.0f }, delayHigh{ 0.0f };       // seconds
        f32 chance{ 1.0f };
        bool loops{ false };
        std::vector<SoundCase> cases;
        std::vector<SoundCurve> curves;                // by a number that somebody gives: "speed"; "distance" is always there
    };
    enum class WhenFull : i32 { StopOldest, StopQuietest, PlayNone };
    struct Sound
    {
        std::string bus{ "World" };
        f32 volume{ 0.0f };        // dB
        bool in3D{ true };
        f32 nearest{ 1.5f }, farthest{ 45.0f };        // m: full volume up to there; silence from there on
        f32 width{ 0.0f };         // 0 a point, 1 from all around
        bool blocked{ true };      // walls make it duller and quieter
        f32 doppler{ 1.0f };
        f32 reverb{ 1.0f };
        i32 most{ 8 };             // at once
        WhenFull whenFull{ WhenFull::StopOldest };
        f32 pause{ 0.0f };         // seconds before it can be heard again
        f32 priority{ 1.0f };
        f32 fadeIn{ 0.0f }, fadeOut{ 0.1f };
        std::string said, speaker;  // T25.10: its subtitle; "First sentence. | Second one." are shown one after the other
        std::vector<SoundLayer> layers;
        [[nodiscard]] bool loops() const noexcept { for (const SoundLayer& l : layers) if (l.on && l.loops) return true; return false; }
    };

    // ---- music: states; tracks that two states share go on ----
    struct MusicTrack { std::string path; f32 volume{ 0.0f }; };
    enum class MusicChange : i32 { AtOnce, Beat, Bar, End };
    struct MusicState
    {
        std::string name{ "State" };
        std::string when;          // a fact of the game: it plays while that is true. The first state in the list that fits wins.
        std::vector<MusicTrack> tracks;
        MusicChange change{ MusicChange::Bar };        // when it can begin
        bool samePlace{ true };    // it goes on at the bar where the one before was, otherwise at its start
        f32 fade{ 1.0f };          // seconds
        bool loops{ true };
        std::string then;          // the state after it, if it does not loop
        std::string hit;           // a file that is played over the change
    };
    struct Music
    {
        std::string bus{ "Music" };
        f32 volume{ 0.0f }, beatsPerMinute{ 120.0f };
        i32 beatsPerBar{ 4 };
        std::vector<MusicState> states;
        [[nodiscard]] const MusicState* state(std::string_view name) const;
    };

    // ---- the mixer: buses into buses, the first one is the master ----
    struct Bus { std::string name, into; f32 volume{ 0.0f }, cutoff{ 20000.0f }; bool window{ false }; };  // window: in the loudness window
    struct Duck { std::string bus, by; f32 threshold{ -36.0f }, lower{ -8.0f }, attack{ 0.08f }, release{ 0.6f }; };  // `bus` is lowered while `by` is heard
    struct SnapshotBus { std::string bus; f32 volume{ 0.0f }, cutoff{ 20000.0f }; };
    struct Snapshot { std::string name; f32 fade{ 0.5f }; std::vector<SnapshotBus> buses; };
    struct MixDocument
    {
        std::vector<Bus> buses;
        std::vector<Duck> ducks;
        std::vector<Snapshot> snapshots;
        std::string hits;                  // the sound of things that hit something; its word "ground" is what they are made of
        bool window{ true };               // T26.13: loud sounds push the others down, for the buses that say so (Mixer.h, WindowSetup)
        f32 loudest{ -8.0f }, range{ 36.0f }, recover{ 20.0f };
        f32 surroundings{ 0.6f };          // how much reverb the walls around the listener make where no Sound Zone says something
        [[nodiscard]] i32 bus(std::string_view name) const;  // -1: there is none
    };
    [[nodiscard]] const MixDocument& standardMix();  // for projects without a file

    // T26.13: voices by language. "Hello.de.wav" beside "Hello.wav" is the same line in German, and is played instead of it while that
    // is what the player hears. Everything that names "Hello.wav" stays as it is; a line nobody recorded is heard as it was written.
    void setSpokenLanguage(std::string code);  // "de", "pt-BR"; "de-AT" takes "de", too
    [[nodiscard]] const std::string& spokenLanguage();
    [[nodiscard]] std::string spokenPath(std::string_view path, std::string_view code);
    [[nodiscard]] u64 spoken(const content::AssetDatabase& assets, u64 clip);  // that file, or the clip itself
    [[nodiscard]] u32 recordedLines(const content::AssetDatabase& assets, std::string_view code);  // how many files there are of a language

    [[nodiscard]] std::optional<Sound> readSound(const std::string& text, std::string& error);
    [[nodiscard]] std::string writeSound(const Sound& s);
    [[nodiscard]] std::optional<Music> readMusic(const std::string& text, std::string& error);
    [[nodiscard]] std::string writeMusic(const Music& m);
    [[nodiscard]] std::optional<MixDocument> readMix(const std::string& text, std::string& error);
    [[nodiscard]] std::string writeMix(const MixDocument& m);

    // An asset is one of the three, by the end of its path.
    bool updateSoundAsset(content::AssetDatabase& assets, u64 id, const std::string& json, std::string& error);
    u64 loadSoundFile(content::AssetDatabase& assets, const std::string& path);  // one of the three from disk; 0: there is none
    // Everything in Content/Audio, with the files that are sounds.
    struct FoundSounds { u32 clips{ 0 }, sounds{ 0 }; };
    FoundSounds scanSounds(content::AssetDatabase& assets);

    [[nodiscard]] std::string checkSounds(content::AssetDatabase& assets);       // files; empty = passed
}
