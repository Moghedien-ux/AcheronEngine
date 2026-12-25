#pragma once
// =====================================================================================
// T26.12: Crowds. A pose is worked out as often as its movement can be seen, poses between
// are blended, those of characters that are only a few pixels tall stay for some frames,
// and the farthest take the pose of somebody who moves the same way.
//
// How often: the error of a line between two poses is a * t^2 / 8 (a: how strongly limbs
// change their way), that of a pose that stays while the body goes on is v * t. Both are
// kept below a share of a pixel, so it follows distance, lens and resolution by itself.
// A number of new poses a frame is the upper limit; when more were due, all wait longer.
// =====================================================================================
#include <Acheron/Core/Types.h>
#include <Acheron/Math/Math.h>
#include <span>
#include <string>
#include <vector>

namespace acheron::content { class AssetDatabase; }

namespace acheron::anim
{
    struct CrowdView
    {
        DVec3 position{};
        Vec3 forward{ 0, 0, 1 };
        f32 cosine{ -1.0f };     // of the cone around what it sees; -1 = everything
        f32 pixels{ 1000.0f };   // height of a thing of 1 m, 1 m away, in rendered pixels
    };
    [[nodiscard]] CrowdView crowdView(const DVec3& position, const Vec3& forward, f32 fovDegrees, f32 width, f32 height) noexcept;

    struct CrowdSettings
    {
        bool enabled{ true };    // --no-crowd-lod
        f32 error{ 0.5f };       // pixels
        u32 poses{ 200 };        // new ones a frame, at most (--crowd-poses)
        f32 shared{ 26.0f };     // characters lower than this many pixels share poses; 0 = never
    };
    [[nodiscard]] CrowdSettings& crowdSettings() noexcept;

    // One character of the plan
    struct CrowdMember
    {
        DVec3 position{};
        f32 radius{ 1.0f };
        bool whole{ false };     // needs a pose every frame: the player's, one that is hit, a face that speaks close by
        u64 alike{ 0 };          // those with the same number look the same from far away; 0 = nobody else looks like this one
        // The answer: seconds between poses and between changes of the picture; 0 = every frame
        f32 pose{ 0.0f }, show{ 0.0f };
        f32 rays{ 0.0f };        // seconds between changes of its shape for ray tracing
        f32 pixels{ 0.0f };      // how tall it is in the nearest view
        f32 scale{ 0.0f };       // pixels of a metre there
        i32 follows{ -1 };       // whose pose it takes; always one that comes before it
        f32 nearer{ 1.0f };      // of one that others follow: how much closer than itself the closest of them is
    };
    void measureCrowd(CrowdMember& member, std::span<const CrowdView> views) noexcept;  // pixels and scale; before the plan
    // Returns by how much all were slowed down to keep to the number of poses (1 = not at all).
    f32 planCrowd(std::span<CrowdMember> members, f32 dt, const CrowdSettings& settings);

    struct CrowdStats
    {
        u32 characters{ 0 }, slower{ 0 }, posed{ 0 }, shown{ 0 }, shared{ 0 };  // of the last frame; posed, shown: characters
        f32 stretch{ 1.0f };
        u64 frames{ 0 }, allPosed{ 0 }, allShown{ 0 }, allShared{ 0 };
    };
    [[nodiscard]] CrowdStats& crowdStats() noexcept;

    [[nodiscard]] std::string checkCrowds(content::AssetDatabase& assets);  // self-test; empty = passed
}
