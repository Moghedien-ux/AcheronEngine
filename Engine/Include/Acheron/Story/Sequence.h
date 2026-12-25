#pragma once

// Scenes that play by themselves: a camera on splines with keyframed time of day and weather (T16.4), and tracks that move
// entities, turn lights, play clips and sounds, show subtitles and send messages (T24.3).
//
// A CinematicSequence is a list of keys (time, position, look target / yaw+pitch, fov,
// solar time and a weather block). Sampling at time t runs centripetal Catmull-Rom
// splines over the positions and the look targets and lerps the scalar channels, so the
// camera path is C1-smooth and cannot overshoot into the terrain the way uniform
// Catmull-Rom can. Time of day lerps on the 24 h circle. Weather channels that a key
// omits carry the previous key's value forward.
//
// File format (JSON, see Cinematics/flyover60.json):
//   { "duration": 60.0,
//     "keys": [ { "t": 0.0, "pos": [x,y,z], "lookAt": [x,y,z] | "yaw": r, "pitch": r,
//                 "fov": 55.0, "timeOfDay": 9.0,
//                 "weather": { "cloudCoverage": 0.25, "cloudDensity": 0.03,
//                              "cloudType": 0.5, "heightFogDensity": 0.0022,
//                              "fogNoise": 0.45, "cirrusCoverage": 0.3,
//                              "exposureEV": 0.0 } }, ... ],     "cut": true on a key: the camera jumps there
//     "tracks": [ { "entity": "Gate",
//                   "faces": true,                                   it looks where it goes
//                   "move":   [ { "t": 0, "pos": [x,y,z], "rot": [degrees], "scale": [x,y,z], "stop": true, "even": true }, ... ],
//                   "fields": [ { "field": "Light.intensity", "keys": [ { "t": 0, "value": 4 }, ... ] } ],
//                   "clips":  [ { "t": 1, "clip": "Content/...", "rate": 1, "bone": "Spine", "fade": 0.2, "stays": false } ] } ],
//     "sounds":   [ { "t": 1, "sound": "builtin://audio/chime", "at": "Gate", "volume": 0.8 } ],
//     "lines":    [ { "t": 1, "seconds": 3, "who": "Npc", "text": "..." } ],
//     "messages": [ { "t": 9, "to": "Gate", "message": "open", "value": 1 } ],   without "to": for all who listen
//     "fade":     [ { "t": 0, "value": 1 }, { "t": 1, "value": 0 } ],            1 = black
//     "blendIn": 0.5, "blendOut": 0.5, "skip": true }
// Everything but the camera keys can be left out, and those too: then the player's view stays.

#include <Acheron/Core/Json.h>
#include <Acheron/Core/Types.h>
#include <Acheron/ECS/Entity.h>
#include <Acheron/Math/Math.h>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace acheron::content { class AssetDatabase; }
namespace acheron::reflect { struct FieldInfo; struct TypeInfo; }
namespace acheron::world { class Scene; struct EnvironmentComponent; }

namespace acheron::story
{
    inline constexpr std::string_view kSequenceExtension = ".achcut";

    struct CinematicKey
    {
        f32 time{ 0.0f };               // seconds from sequence start
        Vec3 position{};
        Vec3 lookAt{};                  // used when hasLookAt, else synthesized from yaw/pitch
        bool hasLookAt{ false };
        f32 yaw{ 0.0f }, pitch{ 0.0f };
        f32 fovDegrees{ 60.0f };
        f32 timeOfDay{ -1.0f };         // solar hours 0..24; < 0 = don't drive the sun
        // Weather (EnvironmentComponent fields); resolved (carried forward) at load time.
        f32 cloudCoverage{ 0.45f }, cloudDensity{ 0.03f }, cloudType{ 0.5f };
        f32 heightFogDensity{ 0.0035f }, fogNoise{ 0.45f }, cirrusCoverage{ 0.4f };
        f32 exposureEV{ 0.0f };
        bool hasExposure{ false };
        // T14.4: optional bokeh depth-of-field keyframes (focusDistance > 0 && fStop > 0 enables cinematic DoF).
        f32 focusDistance{ -1.0f };
        f32 fStop{ -1.0f };
        f32 focalLengthMm{ 50.0f };
        bool hasDof{ false };
        bool cut{ false };              // T24.3: no way from the key before to this one
    };

    struct CinematicSample
    {
        Vec3 position{};
        f32 yaw{ 0.0f }, pitch{ 0.0f }, fovDegrees{ 60.0f };
        f32 timeOfDay{ -1.0f };
        f32 cloudCoverage{ 0.45f }, cloudDensity{ 0.03f }, cloudType{ 0.5f };
        f32 heightFogDensity{ 0.0035f }, fogNoise{ 0.45f }, cirrusCoverage{ 0.4f };
        f32 exposureEV{ 0.0f };
        bool hasExposure{ false };
        f32 focusDistance{ 10.0f };
        f32 fStop{ 2.8f };
        f32 focalLengthMm{ 50.0f };
        bool hasDof{ false };
        u32 shot{ 0 };                  // goes up with every cut
    };

    // Up to four numbers over time. Between keys they never leave the range of the two; at "stop" and at both ends they come to rest.
    struct Curve
    {
        struct Key { f32 time{ 0.0f }; f32 value[4]{}; bool stop{ false }; bool even{ false }; };  // even: in a straight line to the next
        std::vector<Key> keys;
        void sample(f32 t, f32* out, u32 count) const;
    };

    struct SequenceTrack
    {
        std::string entity;
        bool faces{ false };
        Curve position, scale;                                             // may be empty
        struct Turn { f32 time{ 0.0f }; Quat rotation{}; bool even{ false }; };
        std::vector<Turn> turns;
        struct Field { std::string path; Curve curve; bool steps{ false }; u32 count{ 1 }; };  // steps: bools
        std::vector<Field> fields;
        struct Clip { f32 time{ 0.0f }; std::string clip, bone; f32 rate{ 1.0f }, fade{ 0.2f }; bool stays{ false }; };
        std::vector<Clip> clips;
    };

    class CinematicSequence
    {
    public:
        std::vector<CinematicKey> keys;
        f32 duration{ 60.0f };
        bool hasWeather{ false };       // some key says something about it

        // T24.3
        std::vector<SequenceTrack> tracks;
        struct Sound { f32 time{ 0.0f }; std::string sound, at; f32 volume{ 0.8f }; };
        struct Line { f32 time{ 0.0f }, seconds{ 3.0f }; std::string who, text; };
        struct Message { f32 time{ 0.0f }; std::string to, name; JsonValue value; };
        std::vector<Sound> sounds;
        std::vector<Line> lines;
        std::vector<Message> messages;
        Curve fade;
        f32 blendIn{ 0.0f }, blendOut{ 0.0f };
        bool skippable{ true };

        // False with the reason in `err`; then nothing has changed.
        [[nodiscard]] bool read(const JsonValue& root, std::string& err);

        // Loads a sequence file; relative paths resolve against the repo root
        // (build-acheron's parent), so "--cinematic Cinematics/flyover60.json" works
        // from any working directory.
        [[nodiscard]] bool loadJson(const std::string& path, std::string& err);
        // The built-in 60 s fly-over over the Phase 3 demo scene ("--cinematic default").
        [[nodiscard]] static CinematicSequence defaultFlyover();
        // Samples the sequence at time t (seconds); clamps to [0, duration].
        [[nodiscard]] CinematicSample sample(f32 t) const;

    private:
        [[nodiscard]] bool readTracks(const JsonValue& root, std::string& err);
    };

    // The entities and fields a sequence moves, found once, and how they were before.
    class SequenceStage
    {
    public:
        // Whatever is not there is left out, with a line in `problems`.
        void bind(const CinematicSequence& sequence, world::Scene& scene, std::vector<std::string>* problems = nullptr);
        void pose(world::Scene& scene, f32 time);         // puts everything where it is at this time
        void restore(world::Scene& scene);                // as it was when it was bound
        void clear() { m_tracks.clear(); m_sequence = nullptr; }
        [[nodiscard]] bool bound() const noexcept { return m_sequence != nullptr; }

    private:
        struct Field { const reflect::TypeInfo* type{ nullptr }; const reflect::FieldInfo* field{ nullptr }; u32 index{ 0 }; f32 before[4]{}; };
        struct Track { ecs::EntityId entity{ ecs::kNullEntity }; u32 index{ 0 }; std::vector<Field> fields; DVec3 position{}; Quat rotation{}; Vec3 scale{}; };
        std::vector<Track> m_tracks;
        const CinematicSequence* m_sequence{ nullptr };   // has to outlive this
    };

    // The numbers of an entity's components a sequence can move, with their values now.
    struct MovableField { std::string path; f32 value[4]{}; u32 count{ 1 }; };
    [[nodiscard]] std::vector<MovableField> movableFields(world::Scene& scene, ecs::EntityId entity);

    // The weather of a sample. Only when the sequence has some.
    void applyWeather(const CinematicSample& sample, world::EnvironmentComponent& environment);
}
