#pragma once
// One run of the game: levels, facts, saving and loading (T21.7). The Studio's play mode and a packaged game use the same one.
#include <Acheron/Game/Facts.h>
#include <Acheron/Game/GameProject.h>
#include <Acheron/Game/GameServices.h>
#include <Acheron/Game/LevelStream.h>
#include <Acheron/Game/SaveGame.h>
#include <Acheron/World/LargeTerrain.h>
#include <deque>
#include <functional>
#include <future>
#include <map>
#include <memory>

namespace acheron { class JobSystem; }
namespace acheron::audio { class SpatialAudio; }
namespace acheron::entity { class EntityRuntime; }
namespace acheron::physics { class SimPhysics; }
namespace acheron::script { class ScriptRuntime; }
namespace acheron::story { class StorySystem; }
namespace acheron::net { class NetGame; }

namespace acheron::game
{
    class GameScreens;

    struct GameSystems
    {
        world::Scene& scene;
        content::AssetDatabase& assets;
        entity::EntityRuntime& entities;
        physics::SimPhysics& physics;
        script::ScriptRuntime& scripts;
        audio::SpatialAudio& audio;
        JobSystem& jobs;
    };

    struct SaveTimes { f64 collectMs{ 0.0 }, writeMs{ 0.0 }, loadMs{ 0.0 }; u64 bytes{ 0 }; };  // collect: on the main thread

    class GameSession final : public GameServices, NonCopyable
    {
    public:
        explicit GameSession(const GameSystems& systems);
        ~GameSession() override;

        GameProject project;
        platform::InputMap controls;      // the project's, with the player's changes
        std::filesystem::path folder;     // of the saves
        std::vector<AddOn> installed;     // T26.14: the add-ons that are there
        struct Trouble { std::string text, what; } trouble;  // why a save was not loaded, for the menu; what stands for {}
        [[nodiscard]] std::string missing(const SaveInfo& save) const;  // the first add-on it needs and that is not there
        std::function<std::optional<JsonValue>(const std::string&)> readLevel;  // the scene document; its materials are known by then
        std::optional<DVec3> viewer;                                            // T25.4: where the camera is; set it every frame
        [[nodiscard]] LevelStream& stream() noexcept { return m_stream; }       // set its readPiece
        std::function<std::string()> cannotSave;                                // the reason, or nothing
        std::function<void(const std::string& level, bool terrainsKept)> opened;  // another scene is there: cameras, terrains

        // The scene is loaded and becomes the first level of a new game.
        // `document`: what the scene was made from, when that is the first piece of a large world in a package.
        void begin(std::string level, const JsonValue* document = nullptr);
        void end();  // logic gets stop(); a save on its way is finished
        [[nodiscard]] bool running() const noexcept { return m_running; }

        struct Result { bool levelOpened{ false }, quit{ false }; };
        // After each frame, also while the game stands still: carries out what was asked for. `input`: for the quick keys.
        Result update(f32 dt, const platform::InputState* input);

        void requestSave(std::string slot, std::string note, ecs::EntityId asker) override;
        void requestLoad(std::string slot) override;
        void requestLevel(std::string path) override;
        void requestRestart() override;
        void requestFresh(std::string path);  // T25.8: a level as it was made, whatever was left there
        void requestQuit() override;
        [[nodiscard]] bool hasSave(const std::string& slot) const override;
        [[nodiscard]] std::string level() const override { return m_level; }

        bool showScreen(const std::string& name) override;
        void hideScreen(const std::string& name) override;
        [[nodiscard]] bool isScreenOpen(const std::string& name) override;
        bool playScreen(const std::string& name, const std::string& animation) override;
        bool setScreenValue(const std::string& name, const std::string& parameter, FactValue value) override;
        void setScreenList(const std::string& list, std::vector<ScreenRow> rows) override;
        void setLanguage(const std::string& code) override;  // T25.10
        void subtitle(const std::string& text, f32 seconds, const std::string& speaker) override;
        bool playFilm(const std::string& path, bool canSkip) override;  // T26.9
        void stopFilm() override;
        [[nodiscard]] bool filmPlaying(ecs::EntityId screen) override;
        void requestHost() override;
        void requestJoin(std::string address) override;
        void requestLeave() override;
        void searchGames() override;
        [[nodiscard]] std::vector<ScreenRow> foundGames() const override;
        [[nodiscard]] std::vector<ScreenRow> networkPlayers() const override;
        [[nodiscard]] std::string networkState() const override;
        [[nodiscard]] std::string networkError() const override;
        [[nodiscard]] std::vector<ScreenRow> addOns() const override;
        net::NetGame* network{ nullptr };  // T25.8: sets itself
        bool guest{ false };               // of a game at another computer: levels and saves are its business

        [[nodiscard]] GameScreens& ui() noexcept { return *m_ui; }  // T24.4: HUD, menu; the program updates and draws them

        [[nodiscard]] story::StorySystem& story() noexcept { return *m_story; }  // T24.3: quests, conversations, cutscenes

        [[nodiscard]] world::TerrainStores firstTerrains() const;  // of the first level, to put them back when play ends
        [[nodiscard]] bool saving() const noexcept { return m_writing.valid(); }
        void finishSaving();  // waits
        [[nodiscard]] f64 playTime() const noexcept { return m_playTime; }
        [[nodiscard]] const SaveTimes& times() const noexcept { return m_times; }
        [[nodiscard]] u32 saved() const noexcept { return m_saved; }
        [[nodiscard]] u32 loaded() const noexcept { return m_loaded; }

    private:
        enum class Wish { Save, Load, Level, Restart, Fresh };
        struct Request { Wish wish; std::string what, note; ecs::EntityId asker{ ecs::kNullEntity }; };
        struct Written { bool ok{ false }; std::string error; u64 bytes{ 0 }; f64 ms{ 0.0 }; };

        void startPlaying(const JsonValue* state, bool whole);
        bool openLevel(const std::string& path, const JsonValue* state);
        struct Base { std::shared_ptr<const JsonValue> document; std::vector<world::LevelCell> cells; };  // the level as it was made
        [[nodiscard]] std::shared_ptr<const Base> baseOf(const JsonValue* document) const;
        struct Collected { JsonValue::Object state; std::shared_ptr<LevelStream::Collected> parts; };
        [[nodiscard]] Collected collect();  // of this level: the whole scene, not yet a difference
        [[nodiscard]] static JsonValue shorten(const JsonValue& base, Collected collected);
        void save(const Request& r);
        bool load(const std::string& slot);
        void written();

        GameSystems m_s;
        std::unique_ptr<GameScreens> m_ui;
        std::unique_ptr<story::StorySystem> m_story;
        std::string m_level, m_firstLevel;
        std::shared_ptr<const Base> m_base, m_firstBase;
        LevelStream m_stream;
        world::TerrainStores m_firstTerrains;
        std::map<std::string, JsonValue> m_left;  // the levels that were visited, as they were left
        std::deque<Request> m_requests;
        std::future<Written> m_writing;
        Request m_written;  // the request that is being written
        SaveTimes m_times;
        f64 m_playTime{ 0.0 };
        u32 m_saved{ 0 }, m_loaded{ 0 };
        bool m_running{ false }, m_quit{ false };
    };

    // Self-test of facts, differences, files and of a level that is saved, loaded and goes on. Empty = passed.
    [[nodiscard]] std::string checkGame(content::AssetDatabase& assets, JobSystem& jobs, std::string& report);
}
