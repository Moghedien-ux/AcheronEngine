#pragma once
// T26.11: motion matching. A state of an animation graph that has a set of clips and no transitions: about ten times a second it looks for
// the moment in all of them that goes best with what the body does now and with where it is wanted, and goes on from there.
// S. Clavet, "Motion Matching and The Road to Next-Gen Animation", GDC 2016; D. Holden et al., "Learned Motion Matching", SIGGRAPH 2020
// (what the numbers of a moment are and how they are weighed). Docs/Gameplay/Phase26.md.
#include <Acheron/Anim/AnimRuntime.h>
#include <Acheron/Anim/AnimSystem.h>
#include <Acheron/Anim/BodyPlacement.h>
#include <array>
#include <memory>
#include <string>
#include <vector>

namespace acheron::anim
{
    // Off (--no-motion-matching): such a state plays the going clip whose speed is nearest, and the controller moves the body.
    void setMotionMatchingEnabled(bool enabled) noexcept;
    [[nodiscard]] bool motionMatchingEnabled() noexcept;

    struct MatchSettings
    {
        bool moves{ true };     // the clips move the character; off: its controller does, and the clips follow
        f32 path{ 3.0f };       // how much it counts to go where it is wanted
        f32 body{ 1.0f };       // how much it counts to go on from the pose it is in
        f32 reach{ 0.3f };      // s in which it wants to be at the wished speed
        f32 every{ 0.1f };      // s between two searches; a new wish is answered at once
        f32 blend{ 0.25f };     // s from one place to another
        bool hold{ true };      // feet that stand in the clip do not slide
        f32 steer{ 160.0f };    // degrees/s it is turned besides what the clips turn, to go exactly where it is wanted
        std::vector<std::string> feet;  // names of the foot bones; none = found by the shape of the skeleton
    };

    struct MatchDef  // shared by all characters with the graph
    {
        MatchSettings settings;
        std::vector<u64> clips;
    };

    // What is wanted of a body, in its own space (x right, z ahead).
    struct MatchWish
    {
        Vec3 speed{};         // m/s, wanted
        Vec3 now{};           // m/s, as it goes; used when the controller moves it
        f32 turn{ 0.0f };     // rad to where it should look
        bool free{ false };   // it stands on the ground and nothing else moves it: the clips may
        // Its way and turn since the frame before, seen from where it was then; without what a lift does
        Vec3 went{};
        f32 wentTurn{ 0.0f };
        bool stands{ false }; // these are known and it is on the ground: feet that stand in the clip stay where they are
    };

    inline constexpr u32 kMatchPath = 12;             // numbers of the path: place and facing at three moments
    inline constexpr f32 kMatchAhead[3] = { 0.2f, 0.4f, 0.7f };  // s

    struct MatchSet  // the clips as numbers, for one skeleton
    {
        struct Clip
        {
            u64 id{ 0 };
            u32 revision{ 0 }, first{ 0 }, count{ 0 };
            f32 step{ 1.0f / 30.0f }, duration{ 1.0f }, speed{ 0.0f };  // speed: m/s on average
            bool loops{ false }, travels{ false };
            Vec3 ground{};    // m/s: the way of a clip that goes on the spot
        };
        std::vector<Clip> clips;
        std::vector<u16> clipOf;     // by moment
        std::vector<u8> target;      // by moment: one may go there
        std::vector<f32> restTurn;   // by moment: rad the clip still turns to its end
        std::vector<Vec3> speed;     // by moment: m/s
        std::vector<f32> rows;       // by moment: `width` numbers, weighed
        std::vector<f32> low, high;  // by 16 moments: bounds of the rows
        std::vector<f32> weight;     // of each number
        std::vector<u8> stands;      // by moment: a bit for each foot that stands
        LegRig legs;
        Vec3 front{};                // where its going clips go
        u32 width{ 0 }, moments{ 0 }, skipped{ 0 };  // skipped: clips that are not there
        f32 buildMs{ 0.0f };
    };
    inline constexpr u32 kMatchBlock = 16;

    [[nodiscard]] std::shared_ptr<const MatchSet> buildMatchSet(const content::SkeletonAsset& skel, const content::AssetDatabase& assets, const MatchDef& def);
    // The path as the first numbers of a row: from `now` to the wished speed and turn.
    void writeWishedPath(const MatchSettings& settings, const Vec3& now, const MatchWish& wish, f32 out[kMatchPath]) noexcept;
    // The best moment for `row` (weighed), kInvalidIndex = none. `from`, `to`: moments left out. `bodyToo` false: only the path counts.
    [[nodiscard]] u32 findMoment(const MatchSet& set, const f32* row, u32 from, u32 to, bool bodyToo, f32& cost) noexcept;

    struct MatchRun  // of one character
    {
        std::shared_ptr<const MatchSet> set;
        u64 skeleton{ 0 };
        i32 clip{ -1 };
        f32 time{ 0.0f }, before{ 0.0f };   // s in the clip, now and a frame ago (`time` can be over the end of a loop)
        f32 rate{ 1.0f }, since{ 0.0f }, sinceJump{ 0.0f };
        f32 cost{ 0.0f }, wrong{ 0.0f };    // wrong: s it was wanted the way its clips do not go
        u32 jumps{ 0 };
        Vec3 carry{}, going{};              // m/s: what is left of the speed before a jump; its speed now
        f32 carryTurn{ 0.0f }, turning{ 0.0f };
        MatchWish asked;                    // at the last search
        bool led{ false };                  // the clips move it
        bool plain{ false };                // played without matching
        InertialBlendState blend;
        Pose last, prev;
        f32 lastDt{ 0.0f };
        u32 poses{ 0 };
        struct Foot { Vec3 at{}, off{}; bool held{ false }; };
        std::array<Foot, 4> feet{};         // `at`: where it was shown, `off`: from the clip
        AnimSampleCursor cursor;
        std::vector<f32> row;

        void restart() noexcept { clip = -1; since = 1e9f; poses = 0; carry = {}; carryTurn = 0.0f; led = false; feet = {}; blend.reset(); }
    };

    // Goes on by `dt` seconds. `moved`: the way of this step (empty when the controller moves it).
    void playMatch(MatchRun& run, const MatchDef& def, const content::SkeletonAsset& skel, const content::AssetDatabase& assets, const MatchWish& wish,
                   f32 dt, Pose& out, RootMotionDelta* moved);
    // The pose `ahead` seconds from now, without going on.
    void peekMatch(MatchRun& run, const MatchDef& def, const content::SkeletonAsset& skel, const content::AssetDatabase& assets, const MatchWish& wish, f32 ahead, Pose& out);

    struct MatchStats { u64 searches{ 0 }, plays{ 0 }; f64 searchMs{ 0.0 }, playMs{ 0.0 }; u32 sets{ 0 }, moments{ 0 }; };
    [[nodiscard]] MatchStats matchStats() noexcept;  // since the start

    [[nodiscard]] std::string checkMotionMatch(content::AssetDatabase& assets);  // self-test: empty = passed
}
