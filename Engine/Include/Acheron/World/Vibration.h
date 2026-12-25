#pragma once
// T26.13: what the hands feel. Scripts, effects and the shaking of cameras ask for it; each player gets what concerns them, by where they are.
// Two motors, as gamepads have them: a heavy one for blows, a light one for what trembles. Docs/Gameplay/Phase26.md, section T26.13.
#include <Acheron/ECS/Registry.h>
#include <Acheron/Math/Math.h>
#include <span>
#include <string>
#include <vector>

namespace acheron::world
{
    class Scene;

    struct Vibration
    {
        f32 low{ 0.0f }, high{ 0.0f };         // 0 .. 1 of the heavy and the light motor
        f32 seconds{ 0.2f };                   // it fades out over them
        f32 radius{ 0.0f };                    // m around `at`, weaker with the way; 0: wherever one is
        DVec3 at{};
        ecs::EntityId of{ ecs::kNullEntity };  // a player: only they. Anything else: everybody
        f32 age{ 0.0f };
    };
    void vibrate(Scene& scene, const Vibration& v);

    struct Hands { ecs::EntityId player{ ecs::kNullEntity }; DVec3 at{}; };  // of one who plays
    struct Felt { f32 low{ 0.0f }, high{ 0.0f }; };
    // Once per frame: time goes on, and out[i] is what hands[i] feel. Shaking cameras are felt by all.
    void stepVibrations(Scene& scene, f32 dt, std::span<const Hands> hands, std::span<Felt> out);

    [[nodiscard]] std::string checkVibration();  // self-test, empty = passed
}
