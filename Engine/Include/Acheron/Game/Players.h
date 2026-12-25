#pragma once
// Up to four players at one screen (T25.7): who gets which pad or keys, and the camera of each. A player is an entity with a Character Controller
// (its `player` says which) and a Player Camera (CameraRigComponent). Docs/Gameplay/Phase25.md, section T25.7.
#include <Acheron/Audio/SpatialAudio.h>
#include <Acheron/Entity/EntityRuntime.h>
#include <Acheron/Platform/AppWindow.h>
#include <Acheron/World/GameCamera.h>
#include <Acheron/World/Sprites.h>
#include <Acheron/World/Vibration.h>
#include <array>
#include <span>
#include <string>
#include <vector>

namespace acheron::game
{
    struct PlayerView
    {
        i32 player{ 0 };
        ecs::EntityId entity{ ecs::kNullEntity };
        world::CameraView camera{};
        DVec3 focus{};            // what the picture is about: levels load around it, effects near it run
        DVec3 ear{};
        bool cut{ false };        // jumped in this frame
        bool flat{ false };       // seen from far away through a long lens
        f32 x{ 0.0f }, y{ 0.0f }, w{ 1.0f }, h{ 1.0f };  // its part of the screen
    };

    class Players
    {
    public:
        void reset() { *this = {}; }
        // At the start of a frame. The input to hand on: that of one player, or of all with what each of them does (InputState::of).
        // `mouse`: its movement turns cameras.
        const platform::InputState* begin(world::Scene& scene, const platform::InputState* in, f32 dt, bool mouse);
        // After the transforms: the pictures. `aspect` of the whole screen.
        void update(world::Scene& scene, f32 dt, f32 aspect, const world::CameraShot* shot = nullptr);

        [[nodiscard]] bool active() const noexcept { return m_count > 0; }  // there is a player with a camera: it decides what is seen
        [[nodiscard]] u32 count() const noexcept { return m_count; }
        [[nodiscard]] Vec3 forward() const noexcept { return m_inputs.forward[numberOf(m_first)]; }  // of the first
        [[nodiscard]] std::span<const PlayerView> views() const noexcept { return m_views; }
        [[nodiscard]] std::span<const DVec3> focuses() const noexcept { return m_focuses; }  // of the views
        // T26.13: what each gamepad does now, by its number (AppWindow::vibrate). It lies still while its player uses the keys. Without
        // players the one at `eye` feels everything. Once per frame of the game.
        [[nodiscard]] std::array<world::Felt, 4> feel(world::Scene& scene, const platform::InputState& in, const DVec3& eye, f32 dt);
        [[nodiscard]] world::Felt mostFelt() const noexcept { return m_most; }  // of all players since the start, with or without a gamepad
        [[nodiscard]] bool showsMouse() const noexcept { return !m_turns; }  // nobody turns a camera with it

    private:
        struct One
        {
            ecs::EntityId entity{ ecs::kNullEntity };
            platform::InputState input;
            world::GameCamera camera;
        };
        std::array<One, 4> m_of{};
        platform::InputState m_all;
        [[nodiscard]] usize numberOf(u32 slot) const noexcept { return m_only >= 0 ? static_cast<usize>(m_only) : slot; }
        platform::PlayerInputs m_inputs;
        std::vector<PlayerView> m_views;
        std::vector<DVec3> m_focuses;
        u32 m_count{ 0 }, m_first{ 0 }, m_shown{ 0 };
        world::Felt m_most{};
        i32 m_only{ -1 };  // T25.8: in a game on several computers the one here; it has the first place
        bool m_turns{ false };
    };

    // The input of `count` players (1 .. 4) out of one keyboard, one mouse and the pads. As many pads as players: one each. Fewer: the first player
    // has keyboard and mouse, and if there are still too few pads the last has the right side of the keyboard: arrows to move, Enter to jump,
    // Backspace to use, Delete, Insert and Home for attack, heavy attack and dodge, End to sprint.
    void shareInput(const platform::InputState& in, u32 count, std::span<platform::InputState> out);
    // Where the part of player `i` of `n` is on the screen.
    [[nodiscard]] std::array<f32, 4> screenPart(u32 i, u32 n, bool stacked);
    inline constexpr f32 kFlatLens = 5.0f;  // degrees: what is called flat is seen through this from far behind

    [[nodiscard]] entity::Viewer viewerOf(const PlayerView& view);
    void hearPlayers(audio::SpatialAudio& audio, std::span<const PlayerView> views);  // the ears of all but the first
    [[nodiscard]] world::SpriteEye eyeOf(const world::CameraView& camera);
    [[nodiscard]] std::string checkPlayers();  // self-test, empty = fine
}
