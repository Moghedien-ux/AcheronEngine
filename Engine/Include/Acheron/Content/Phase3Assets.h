#pragma once
// =====================================================================================
// Phase 3 asset definitions owned by content::AssetDatabase:
//   * SkinWeight, SkeletonAsset, AnimClipAsset (skeletal animation)
//   * AudioClipAsset (spatial audio PCM data)
//   * ScriptAsset (AcheronScript source)
//   * PrefabAsset (reusable entity hierarchy template)
//   * MaterialGraphNode / Link / Asset (node-based shader graph)
// =====================================================================================

#include <Acheron/Core/Types.h>
#include <Acheron/Math/Math.h>
#include <Acheron/Reflect/Reflect.h>
#include <array>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace acheron::anim { struct CompiledAnimGraph; }

namespace acheron::vfx { struct Effect; struct Program; }
namespace acheron::audio { struct Sound; struct Music; struct MixDocument; struct StreamSource; }
namespace acheron::world { struct SpriteSheet; struct FlatMesh; struct WeatherKind; }

namespace acheron::content
{
    // GPU skinning weight per vertex (32 bytes) — matches Shaders/World/Skinning.hlsl
    struct SkinWeight
    {
        u32 joints[4]{ 0, 0, 0, 0 };
        f32 weights[4]{ 1.0f, 0.0f, 0.0f, 0.0f };
    };
    static_assert(sizeof(SkinWeight) == 32);

    // ---- Skeletal Animation ---------------------------------------------------------
    struct BoneInfo
    {
        std::string name;
        i32 parentIndex{ -1 };
        Vec3 restPosition{ 0.0f, 0.0f, 0.0f };
        Quat restRotation{ Quat::identity() };
        Vec3 restScale{ 1.0f, 1.0f, 1.0f };
        Mat4 inverseBindMatrix{};
    };

    struct SkeletonAsset
    {
        u64 id{ 0 };
        std::string path, name;
        std::vector<BoneInfo> bones;

        [[nodiscard]] i32 findBone(std::string_view boneName) const noexcept
        {
            for (usize i = 0; i < bones.size(); ++i)
            {
                if (bones[i].name == boneName) return static_cast<i32>(i);
            }
            return -1;
        }
    };

    struct KeyframeVec3
    {
        f32 time{ 0.0f };
        Vec3 value{ 0.0f, 0.0f, 0.0f };
    };

    struct KeyframeQuat
    {
        f32 time{ 0.0f };
        Quat value{ Quat::identity() };
    };

    struct BoneTrack
    {
        i32 boneIndex{ -1 };
        std::string boneName;
        std::vector<KeyframeVec3> positions;
        std::vector<KeyframeQuat> rotations;
        std::vector<KeyframeVec3> scales;
    };

    // T13.6: a named shape a mesh can blend to: how far its vertices move. Only the ones that do are listed.
    struct MorphTarget
    {
        struct Delta { u32 vertex{ 0 }; Vec3 position{}, normal{}; };
        std::string name;
        std::vector<Delta> deltas;
    };
    // Clips, scripts and components name targets; at runtime the hash stands for the name.
    [[nodiscard]] constexpr u32 morphHash(std::string_view name) noexcept
    {
        u32 h = 2166136261u;
        for (const char c : name) h = (h ^ static_cast<u8>(c)) * 16777619u;
        return h;
    }
    struct KeyframeF32 { f32 time{ 0.0f }, value{ 0.0f }; };
    struct MorphTrack
    {
        std::string name;
        u32 hash{ 0 };
        std::vector<KeyframeF32> keys;
    };

    // T16.3: gameplay/VFX trigger fired when clip playback crosses `time`.
    struct AnimEvent
    {
        f32 time{ 0.0f };
        std::string name;
        f32 value{ 1.0f };
    };

    // T22.1: named float curve authored on an animation clip (foot contact, weapon trail, IK weight, ...).
    struct FloatCurve
    {
        std::string name;
        u32 hash{ 0 };
        std::vector<KeyframeF32> keys;
    };

    // T22.1: quantized key formats for compressed .achanim clips (8 bytes each).
    struct CompressedPosKey
    {
        u16 time{ 0 };       // normalized over [0, duration]
        u16 x{ 0 }, y{ 0 }, z{ 0 };
    };
    static_assert(sizeof(CompressedPosKey) == 8);

    struct CompressedQuatKey
    {
        u16 time{ 0 };       // normalized over [0, duration]
        // Smallest-three 15-bit quantization: bit 15 of a = largestIdx bit 0, bit 15 of b = largestIdx bit 1.
        u16 a{ 0 }, b{ 0 }, c{ 0 };
    };
    static_assert(sizeof(CompressedQuatKey) == 8);

    struct CompressedTrack
    {
        i32 boneIndex{ -1 };
        std::string boneName;
        Vec3 posMin{ 0, 0, 0 }, posExtent{ 0, 0, 0 };
        Vec3 scaleMin{ 1, 1, 1 }, scaleExtent{ 0, 0, 0 };
        u32 posOffset{ 0 }, posCount{ 0 };
        u32 rotOffset{ 0 }, rotCount{ 0 };
        u32 scaleOffset{ 0 }, scaleCount{ 0 };
    };

    struct CompressedClipData
    {
        bool valid{ false };
        u32 uncompressedBytes{ 0 };
        f32 maxErrorMeters{ 0.0f };
        std::vector<CompressedTrack> tracks;
        std::vector<CompressedPosKey> positions;
        std::vector<CompressedQuatKey> rotations;
        std::vector<CompressedPosKey> scales;

        [[nodiscard]] usize memoryBytes() const noexcept
        {
            usize bytes = tracks.size() * (sizeof(CompressedTrack)) +
                          positions.size() * sizeof(CompressedPosKey) +
                          rotations.size() * sizeof(CompressedQuatKey) +
                          scales.size() * sizeof(CompressedPosKey);
            for (const CompressedTrack& t : tracks) bytes += t.boneName.size();
            return bytes;
        }
    };

    // T22.2: how a key leads on. Smooth never swings past its neighbours, Flat stands still for a moment, Hold jumps at the next key.
    enum class KeyEase : u8 { Smooth = 0, Linear, Flat, Hold };
    // T22.2: a clip as its owner made it, by whole frames; the tracks are baked from it. Imported clips have none until they are opened in the editor.
    struct ClipSource
    {
        template <typename T> struct Key { i32 frame{ 0 }; T value{}; KeyEase ease{ KeyEase::Smooth }; };
        template <typename T> using Keys = std::vector<Key<T>>;  // in order, one for a frame
        struct Bone { std::string name; Keys<Vec3> positions; Keys<Quat> rotations; Keys<Vec3> scales; };
        struct Number { std::string name; Keys<f32> keys; };
        struct Event { i32 frame{ 0 }; std::string name; f32 value{ 1.0f }; };
        // T22.3: a hand or foot that is held at a place of its own instead of being moved by the bones above it.
        struct Handle
        {
            std::string name, upper, middle;  // bones; its name is that of the hand or foot
            std::string follows;              // what the place belongs to: a bone, "#ground", or nothing = the character
            Vec3 straight{};                  // where the elbow or knee goes when the limb is stretched, in the model
            Keys<f32> hold;                   // 0 = moved by the bones, 1 = held; no key = held
            Keys<Vec3> places;
            Keys<Quat> turns;
            Keys<f32> bends;                  // degrees the elbow or knee is swung around the limb
        };
        i32 frames{ 30 };
        f32 rate{ 30.0f };
        bool looping{ true }, rootMotion{ false };
        std::string rootBone;
        Vec3 travel{};  // the way the character goes in one go of the clip; its keys are in place
        std::vector<Bone> bones;
        std::vector<Number> morphs, curves;
        std::vector<Event> events;
        std::vector<Handle> handles;
    };

    struct AnimClipAsset
    {
        u64 id{ 0 };
        std::string path, name;
        f32 duration{ 1.0f };
        f32 frameRate{ 30.0f };           // T22.1
        bool looping{ true };
        bool rootMotion{ false };         // T22.1: extract root translation (XZ) + yaw into entity movement
        bool rootMotionY{ false };        // T22.1: also extract vertical root translation
        std::string rootBone;             // T22.1: empty = bone 0 (or "Hips")
        std::vector<BoneTrack> tracks;
        std::vector<MorphTrack> morphs;   // T13.6
        std::vector<FloatCurve> curves;   // T22.1: named float curves
        std::vector<AnimEvent> events;    // T16.3
        CompressedClipData compressed;    // T22.1: optional error-bounded compressed tracks
        std::shared_ptr<const ClipSource> source;  // T22.2: not in packaged games
        u32 revision{ 0 };                // T22.2: another one after every change
    };

    // ---- Spatial Audio --------------------------------------------------------------
    struct AudioClipAsset
    {
        u64 id{ 0 };
        std::string path, name;
        u32 sampleRate{ 44100 };
        u32 channels{ 1 };                                    // 1 or 2; one is better for 3D
        u64 frames{ 0 };
        std::shared_ptr<const std::vector<i16>> pcm16;        // T25.6: interleaved; the mixer keeps what it plays. Or, if it is long:
        std::shared_ptr<const audio::StreamSource> stream;    // read while it plays

        [[nodiscard]] f32 durationSeconds() const noexcept
        {
            return sampleRate ? static_cast<f32>(static_cast<f64>(frames) / sampleRate) : 0.0f;
        }
    };

    // ---- Scripting ------------------------------------------------------------------
    struct ScriptAsset
    {
        u64 id{ 0 };
        std::string path, name;
        std::string filePath;  // optional disk path for hot-reload
        std::string source;
        std::filesystem::file_time_type lastWrite{};
        bool hasFileTime{ false };
    };

    // ---- Prefabs --------------------------------------------------------------------
    struct PrefabAsset
    {
        u64 id{ 0 };
        std::string path, name;
        std::string filePath;
        std::string json;  // AcheronPrefab v1 JSON document
    };

    // ---- Entity classes (T21.1) --------------------------------------------------------
    struct ClassAsset
    {
        u64 id{ 0 };
        std::string path, name;
        std::string filePath;
        std::string json;  // AcheronClass v1 JSON document
    };

    // ---- Animation Graphs (T22.4) ---------------------------------------------------
    struct AnimGraphAsset
    {
        u64 id{ 0 };
        std::string path, name;
        std::string filePath;
        std::string json;  // AcheronAnimGraph v1 JSON document
        std::filesystem::file_time_type lastWrite{};
        bool hasFileTime{ false };
        u32 revision{ 1 };
        std::shared_ptr<const anim::CompiledAnimGraph> compiled;
        std::string compileError;
    };

    // ---- Particle effects (T25.5) ---------------------------------------------------
    struct EffectAsset
    {
        u64 id{ 0 };
        std::string path, name;
        std::string json;  // AcheronEffect v1 JSON document
        u32 revision{ 0 };
        std::shared_ptr<const vfx::Effect> effect;
        std::vector<std::shared_ptr<const vfx::Program>> programs;  // one per layer
    };

    // ---- Sounds, music, the mixer (T25.6): one of the three, by the end of the path ---
    struct SoundAsset
    {
        u64 id{ 0 };
        std::string path, name;
        std::string json;
        u32 revision{ 0 };
        std::shared_ptr<const audio::Sound> sound;
        std::shared_ptr<const audio::Music> music;
        std::shared_ptr<const audio::MixDocument> mix;
    };

    // ---- Sprites and tiles (T25.7): .achsprite --------------------------------------
    struct SpriteLook  // made from the image of a sheet
    {
        u64 hash{ 0 };
        std::vector<u8> rgba;                      // the image itself
        u32 width{ 0 }, height{ 0 };
        i32 columns{ 0 }, rows{ 0 };
        u32 atlasWidth{ 0 }, atlasHeight{ 0 };     // the frames with some room around each
        u64 texture{ 0 }, normals{ 0 }, glow{ 0 };
        std::vector<std::shared_ptr<const world::FlatMesh>> flats;  // by frame, when it was asked for
        struct Made { u64 mesh{ 0 }; u32 revision{ 0 }; };
        std::unordered_map<u32, Made> meshes, materials;
    };
    struct SpriteAsset
    {
        u64 id{ 0 };
        std::string path, name;
        std::string json;
        u32 revision{ 0 };
        std::shared_ptr<const world::SpriteSheet> sheet;
        std::shared_ptr<SpriteLook> look;
    };

    // ---- Weather (T26.1): .achweather -----------------------------------------------
    struct WeatherAsset
    {
        u64 id{ 0 };
        std::string path, name;
        std::string json;
        u32 revision{ 0 };
        std::shared_ptr<const world::WeatherKind> kind;
    };

    // ---- Node-Based Material Graph --------------------------------------------------
    enum class MatNodeKind : u8
    {
        PbrOutput = 0,
        ConstantFloat,
        ConstantVec3,
        TexCoord,
        Time,
        WorldPos,
        WorldNormal,
        ViewDir,
        TextureSample,
        Add,
        Subtract,
        Multiply,
        Lerp,
        Clamp,
        Sin,
        Power,
        OneMinus,
        Fresnel,
        Checker,
        Noise2D,
        Split,
        Combine,
        Count
    };

    struct MatGraphNode
    {
        u32 id{ 0 };
        MatNodeKind kind{ MatNodeKind::ConstantFloat };
        Vec2 pos{ 0.0f, 0.0f };
        std::string title;
        f32 scalar{ 0.5f };
        Vec3 vec3{ 0.8f, 0.8f, 0.8f };
        reflect::AssetRef texture{};
    };

    struct MatGraphLink
    {
        u32 id{ 0 };
        u32 fromNode{ 0 };
        u32 fromSlot{ 0 };
        u32 toNode{ 0 };
        u32 toSlot{ 0 };
    };

    struct MaterialGraphAsset
    {
        u64 id{ 0 };
        std::string path, name;
        std::vector<MatGraphNode> nodes;
        std::vector<MatGraphLink> links;
        u32 nextId{ 100 };
        u64 revision{ 1 };
        std::string generatedHlsl;
        std::string compileError;
        bool dirty{ true };
    };
}
