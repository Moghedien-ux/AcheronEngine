#pragma once
// T26.9: pictures that are drawn while the program runs and are used like any other texture, by the name "live://...":
//   a camera's   ScreenComponent, "live://Name"      a screen in the world, a mark in a menu, the pattern of a lamp
//   a film's     ScreenComponent, or the whole screen (playFilm)
//   a thing's    a mesh, a class or a character of the game on a small stage of its own, turned in a menu ("thing" widget)
// What is shown is always the picture finished last: nobody waits, and a screen may show itself.
#include <Acheron/Render/Film.h>
#include <Acheron/Render/ThingWish.h>
#include <Acheron/Render/WorldRenderer.h>

#include <functional>
#include <future>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace acheron::audio { class SpatialAudio; }
namespace acheron::entity { class ClassLibrary; }

namespace acheron::render
{
    struct LivePictureStats
    {
        u32 screens{ 0 }, cameras{ 0 }, films{ 0 }, things{ 0 };  // held now
        u64 views{ 0 }, filmPictures{ 0 }, thingViews{ 0 };       // drawn since the start
        u32 late{ 0 };                                            // pictures of films dropped, their time had passed
        f64 cpuMs{ 0.0 };
        u64 frames{ 0 };
    };

    class LivePictures : NonCopyable
    {
    public:
        LivePictures(gfx::GfxDevice& device, content::AssetDatabase& assets);
        ~LivePictures();
        audio::SpatialAudio* audio{ nullptr };

        struct Eye { DVec3 position{}; Vec3 forward{ 0, 0, 1 }; f32 fovY{ 1.0f }, aspect{ 1.78f }; };
        struct Moment
        {
            std::span<const Eye> eyes;          // whoever looks: a screen nobody sees is not drawn
            f32 dt{ 0.0f };                     // s of real time
            bool playing{ false };              // the game runs: films move and are heard
            bool deterministic{ false };        // time goes by dt and not by the clock, and nothing is left for later
            std::span<const ThingWish> things;  // of the menus
            std::span<const u64> seen;          // live textures that a menu shows
        };
        // What was drawn in the last frame can be seen from now on. Before an interface takes its textures: the ones it
        // would take otherwise are drawn anew in this frame. update() does it too, for those whose interface comes later.
        void turn();
        // Once per frame, before the renderer.
        void update(world::Scene& scene, const RenderSettings& settings, const Moment& now);
        // After the game's own views.
        void addPasses(gfx::RenderGraph& graph, WorldRenderer& renderer, world::Scene& scene, const RenderView& main, const RenderSettings& settings);

        // One film over the whole screen; it takes the place of the one before.
        bool playFilm(const std::string& path, f32 volume = 1.0f, bool loop = false);
        void stopFilm();
        [[nodiscard]] bool filmPlaying() const;           // or about to
        [[nodiscard]] f64 filmSeconds() const;
        [[nodiscard]] u64 filmTexture() const;            // 0: there is nothing to see yet
        [[nodiscard]] Vec2 filmSize() const;
        [[nodiscard]] const FilmLine* filmLine() const;   // what is said now (Name.de.srt or Name.srt beside the film)
        std::string language{ "en" };

        [[nodiscard]] bool screenPlaying(const world::Scene& scene, ecs::EntityId screen) const;  // its film has not ended
        void restart(const world::Scene& scene, ecs::EntityId screen);

        void clear();  // a level ends: all but the film over the whole screen
        [[nodiscard]] const LivePictureStats& stats() const noexcept { return m_stats; }
        [[nodiscard]] std::string report() const;  // empty: nothing was shown

    private:
        struct Slot;
        Slot& slot(const std::string& path);
        void release(Slot& s);
        bool resize(Slot& s, u32 width, u32 height, u32 finer);
        void openFilm(Slot& s, const std::string& file);
        void closeFilm(Slot& s);
        void stepFilm(Slot& s, const Moment& now, bool playing);
        void buildStage(Slot& s, world::Scene& game);
        void poseStage(Slot& s, world::Scene& game, const DVec3& at);
        void addFinish(gfx::RenderGraph& graph, Slot& s, gfx::RGTexture from, bool clear);

        gfx::GfxDevice& m_device;
        content::AssetDatabase& m_assets;
        std::unique_ptr<entity::ClassLibrary> m_classes;
        gfx::PipelineHandle m_film, m_take, m_mip;
        std::unordered_map<std::string, std::unique_ptr<Slot>> m_slots;
        std::vector<Slot*> m_views;       // of cameras, to draw this frame
        std::vector<u32> m_freeViews;     // numbers of viewports that are free again
        u32 m_nextView{ 0 };
        u64 m_tick{ 0 };
        f64 m_time{ 0.0 };
        std::vector<u64> m_wanted;
        LivePictureStats m_stats;
    };

    [[nodiscard]] std::string screenPath(const world::Scene& scene, ecs::EntityId e);  // "live://Name", or one of its own

    [[nodiscard]] std::string checkLivePictures(content::AssetDatabase& assets);  // self-test without the graphics card, empty = passed
}
