#pragma once
// T26.15: takes the picture of a World Map entity. A camera far above looks straight down through a long lens, piece by piece; the pieces
// are set together by the height of the ground, so that hills do not break at their seams. Docs/Gameplay/Phase26.md, section T26.15.
#include <Acheron/Render/WorldRenderer.h>
#include <Acheron/World/WorldMap.h>
#include <string>
#include <vector>

namespace acheron::editor
{
    class MapMaker
    {
    public:
        static constexpr u32 kPiece = 1024, kRim = 48;  // pixels of a picture; of them at each side only to be sure

        // False: there is nothing to take it of.
        bool begin(const world::Scene& scene, ecs::EntityId map);
        void cancel() { m_running = false; }
        [[nodiscard]] bool running() const noexcept { return m_running; }
        [[nodiscard]] ecs::EntityId map() const noexcept { return m_map; }
        [[nodiscard]] u32 pieces() const noexcept { return m_across * m_down; }
        [[nodiscard]] u32 piece() const noexcept { return m_piece; }

        [[nodiscard]] render::RenderView view() const;
        [[nodiscard]] bool cut() const noexcept { return m_waited == 0; }
        [[nodiscard]] static render::RenderSettings settings(const render::RenderSettings& own, const world::Scene& scene);

        // After every frame drawn with view(): true when everything it needs is there and this one shall be kept.
        [[nodiscard]] bool ready(const render::WorldRenderStats& stats);
        // The picture of the piece, RGBA of kPiece x kPiece. True: that was the last one.
        bool take(world::Scene& scene, const u8* rgba, u64 rowPitch);

        // The whole picture, once the last piece was taken.
        [[nodiscard]] const std::vector<u8>& pixels() const noexcept { return m_out; }
        [[nodiscard]] u32 width() const noexcept { return m_width; }
        [[nodiscard]] u32 height() const noexcept { return m_height; }

    private:
        void finish(world::Scene& scene);
        void tintWater(world::Scene& scene);
        [[nodiscard]] f32 groundAt(const world::Scene& scene, f64 x, f64 z, bool& land) const;

        world::WorldMapComponent m_settings;
        ecs::EntityId m_map{ ecs::kNullEntity };
        DVec3 m_centre{};
        bool m_running{ false };
        u32 m_width{ 0 }, m_height{ 0 }, m_across{ 0 }, m_down{ 0 }, m_piece{ 0 }, m_waited{ 0 }, m_calm{ 0 };
        f32 m_metres{ 1 };   // of a pixel
        u32 m_inner{ 1 };    // pixels of the map a piece is for
        f64 m_fine{ 1 };     // m of a pixel of a piece
        f32 m_away{ 0 };     // m from the middle of a piece to the camera
        DVec3 m_middle{};    // of this piece, on the ground
        std::vector<u8> m_out;
        std::vector<f32> m_ground;  // for the height lines and the sea
        void place(const world::Scene& scene);
    };
}
