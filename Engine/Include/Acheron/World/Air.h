#pragma once
// T26.3: one air for everything. The wind of the level with gusts that travel over the land, and what pushes the air: force zones,
// blasts, fast bodies. Plants, grass, effects, cloth, fur, loose bones and bodies all ask the same function; Shaders/World/Air.hlsli
// is the same one for the graphics card, and the self-test compares both.
#include <Acheron/Math/Math.h>
#include <string>
#include <vector>

namespace acheron::world
{
    enum class AirPushKind : u32 { Wind = 0, Pull = 1, Whirl = 2, Blast = 3 };

    // 96 bytes, AirPush in Air.hlsli.
    struct AirPush
    {
        Vec3 center{};        // relative to the origin of the asker (render origin or 0)
        f32  radius{ 1.0f };  // m; nothing beyond it
        Vec3 way{ 0, 1, 0 };  // unit: of a wind, or the axis of a whirl
        f32  speed{ 0.0f };   // m/s where it is strongest
        f32  falloff{ 1.0f }; // 0: the same everywhere inside, 1: nothing at the rim
        f32  front{ 0.0f };   // m, of a blast: how far its wave has come
        AirPushKind kind{ AirPushKind::Wind };
        u32  box{ 0 };        // 1: not a ball but a box, with these sides:
        Vec4 side[3]{};       // xyz: axis / half its length, so that -1..1 is inside
    };
    static_assert(sizeof(AirPush) == 96);

    struct AirBlast { DVec3 at{}; f32 radius{ 5.0f }, speed{ 20.0f }, front{ 0.0f }; };

    inline constexpr u32 kMaxAirPushes = 32;
    inline constexpr i32 kAirTile = 4096;  // m: the gusts repeat after it, so that a moved render origin changes nothing

    struct AirNow
    {
        Vec3 wind{};    // m/s, without gusts
        Vec2 way{};     // m the gusts have come so far, modulo 4 kAirTile (the small ones go 1.25 times as far): a change of the wind never makes them jump
        std::vector<AirPush> pushes;    // absolute places
        std::vector<AirBlast> blasts;   // physics adds them, updateAir lets them run
        bool shared{ false };           // the renderer has worked it out (off: everything has gusts of its own, as before)

        void step(const Vec3& now, f32 dt);
        void limit(const Vec3& eye);  // keeps the kMaxAirPushes that matter most there
    };

    // 0..1, how strong the gust is at a place (absolute, or modulo kAirTile).
    [[nodiscard]] f32 airGust(const AirNow& air, f32 x, f32 z) noexcept;
    [[nodiscard]] f32 airSwirl(const AirNow& air, f32 x, f32 z) noexcept;  // how far the air turns aside, a share of the wind
    // m/s with gusts, swirls and pushes. `origin` is added to `p` for the gusts only.
    [[nodiscard]] Vec3 airPushes(const AirNow& air, const Vec3& p) noexcept;  // without the wind
    [[nodiscard]] Vec3 airAt(const AirNow& air, const Vec3& p, const Vec3& origin = {}) noexcept;

    class Scene;
    // Once a frame: the wind goes on, and zones, blasts and fast bodies become pushes.
    void updateAir(Scene& scene, const Vec3& wind, const DVec3& eye, f32 dt);

    [[nodiscard]] std::string checkAir();  // self-test: empty = passed
}
