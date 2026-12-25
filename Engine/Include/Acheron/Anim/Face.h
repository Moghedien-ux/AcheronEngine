#pragma once
// T26.7: faces that speak, feel, blink and look about, for any mesh with named shapes and for any head with bones in its face.
// Docs/Gameplay/Phase26.md.
#include <Acheron/Anim/AnimSystem.h>
#include <Acheron/Audio/Voice.h>
#include <array>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace acheron { class JobSystem; }
namespace acheron::world { class Scene; struct FaceComponent; }

namespace acheron::anim
{
    void setFacesEnabled(bool enabled) noexcept;  // --no-faces
    [[nodiscard]] bool facesEnabled() noexcept;

    // What a face can do. Everything else (a smile, "oo", surprise) is made of these. L and R are those of the character.
    enum class FaceMove : u8
    {
        JawOpen, MouthWide, MouthRound, LipsPress, LipIn, UpperLipUp, LowerLipDown, SmileL, SmileR, FrownL, FrownR, SneerL, SneerR, CheekUpL, CheekUpR, TongueUp,
        BlinkL, BlinkR, EyeWideL, EyeWideR, SquintL, SquintR, BrowInnerUp, BrowOuterUpL, BrowOuterUpR, BrowDownL, BrowDownR,
        LookLeft, LookRight, LookUp, LookDown,  // 1 = 30 degrees
        Happy, Sad, Angry, Afraid, Surprised, Disgusted,  // for meshes that have one shape for the whole of it
        Count
    };
    inline constexpr usize kFaceMoves = static_cast<usize>(FaceMove::Count);
    using FaceMoves = std::array<f32, kFaceMoves>;
    [[nodiscard]] std::string_view nameOf(FaceMove move) noexcept;  // "jawOpen"
    [[nodiscard]] FaceMoves mood(u32 kind) noexcept;                // 0 neutral, 1 happy, 2 sad, 3 angry, 4 afraid, 5 surprised, 6 disgusted

    // The bones of a face and how far they go. Found by their names and by where they are in the rest pose.
    struct FaceRig
    {
        struct Part
        {
            i32 bone{ -1 };
            FaceMove move{ FaceMove::JawOpen };
            Vec3 shift{};         // in the frame of the parent bone, for a move of 1
            Vec3 axis{ 1, 0, 0 };
            f32 angle{ 0.0f };    // rad
            Vec3 arm{};           // from the middle of the turn to the bone
        };
        std::vector<Part> parts;
        i32 head{ -1 }, neck{ -1 };
        std::vector<i32> eyes;
        std::vector<std::pair<i32, Quat>> rest;  // of head, neck and eyes, model space
        f32 unit{ 0.064f };       // m between the eyes
        Vec3 ahead{ 0, 0, 1 };    // where the face points in the rest pose, model space
        [[nodiscard]] bool empty() const noexcept { return parts.empty() && head < 0; }
    };
    // `names`: "jawOpen = Mouth_A; blinkL = Lid_7": for shapes and bones that are called otherwise.
    [[nodiscard]] FaceRig findFace(const content::SkeletonAsset& skel, std::string_view names = {});
    struct FaceShape { u32 hash{ 0 }; std::string name; FaceMove move{ FaceMove::JawOpen }; f32 weight{ 1.0f }; };
    [[nodiscard]] std::vector<FaceShape> findShapes(const content::MeshAsset& mesh, std::string_view names = {});

    struct FaceState  // of one character; worked out before the poses, which only read it
    {
        FaceMoves moves{}, feels{};
        // speech
        std::shared_ptr<const audio::VoiceShapes> voice;
        u64 clip{ 0 }, playing{ 0 };
        f32 at{ 0.0f }, length{ 0.0f }, pitch{ 1.0f };
        bool speaking{ false };
        ecs::EntityId to{ ecs::kNullEntity };
        audio::MouthNow now;
        // where it looks: directions in the model, rad, 0 = where the body points
        ecs::EntityId seen{ ecs::kNullEntity };
        f32 share{ 0.0f }, headYaw{ 0.0f }, headPitch{ 0.0f }, headYawSpeed{ 0.0f }, headPitchSpeed{ 0.0f }, eyeYaw{ 0.0f }, eyePitch{ 0.0f };
        f32 glanceYaw{ 0.0f }, glancePitch{ 0.0f }, wantYaw{ 0.0f }, wantPitch{ 0.0f }, nextGlance{ 0.0f };
        Vec3 sway{};              // yaw, pitch, roll of the head
        // lids
        f32 nextBlink{ 1.0f }, blink{ -1.0f };
        f64 clock{ 0.0 };
        u32 chance{ 0 }, blinks{ 0 };
        // the head in the frame before
        DVec3 headAt{};
        Vec3 ahead{ 0, 0, 1 };    // where the body points, seen from the entity with the face
        bool placed{ false }, near_{ true };
        f32 lookAgain{ 0.0f };    // until the shapes of meshes without a skeleton are looked up again
        struct Still { ecs::EntityId entity{ ecs::kNullEntity }; std::vector<FaceShape> shapes; };
        std::vector<Still> still;
    };

    // Once per frame, before the poses.
    void updateSceneFaces(world::Scene& scene, const content::AssetDatabase& assets, f32 dt, bool playing, JobSystem* jobs, const DVec3* camera);
    void applyFace(const content::SkeletonAsset& skel, const FaceRig& rig, const FaceState& state, f32 lively, bool looks, Pose& pose);  // looks false: something else turns the head

    // `who`, or the character it belongs to, says something. `playing`: of the sound. `to`: who is meant; none = who is near.
    // False: it has no face.
    bool speak(world::Scene& scene, ecs::EntityId who, u64 clip, u64 playing, f32 seconds, f32 pitch = 1.0f, ecs::EntityId to = ecs::kNullEntity);
    bool speakText(world::Scene& scene, ecs::EntityId who, std::string_view text, ecs::EntityId to = ecs::kNullEntity);  // nobody has recorded it
    void stopSpeaking(world::Scene& scene, u64 playing);  // the sound was stopped
    void silence(world::Scene& scene, ecs::EntityId who);
    [[nodiscard]] world::FaceComponent* faceOf(world::Scene& scene, ecs::EntityId e);

    struct FaceStats { u32 faces{ 0 }, near_{ 0 }, speaking{ 0 }, voicesRead{ 0 }; f64 milliseconds{ 0.0 }, voiceMs{ 0.0 }; };
    [[nodiscard]] const FaceStats& faceStats() noexcept;
    [[nodiscard]] std::string checkFaces(content::AssetDatabase& assets);  // self-test: empty = passed
}
