#pragma once
// The interfaces of a running game (T24.4): its HUD, its menu and whatever its logic opens. The Studio's play mode and a
// packaged game use the same one. What a menu shows and changes is there under names, so that the menu is only a file:
//   setting.quality, setting.vsync, ...   the picture, the sound and the controls      lists "controls", "saves", "slots"
//   quit  restart  level:path  load:slot  save:slot  open:name  close:name  message:Entity.name(value)  rebind:...
// Docs/Gameplay/Phase24.md, section T24.4.
#include <Acheron/Game/Facts.h>
#include <Acheron/Platform/InputMap.h>
#include <Acheron/Render/QualityPresets.h>
#include <Acheron/UI/Interface.h>
#include <filesystem>
#include <memory>
#include <map>
#include <optional>
#include <span>

namespace acheron::render { class LivePictures; struct FilmLine; }

namespace acheron::game
{
    class GameSession;
    struct GameSystems;

    // T25.10: what a player chooses besides the picture and the keys. settings.json next to the game.
    struct PlayerOptions
    {
        std::string language;                          // "": that of Windows, if the game has it
        bool fullscreen{ false };
        std::map<std::string, f32> volumes;            // bus of the mixer -> 0..1
        bool subtitles{ true }, subtitleBack{ true };
        f32 textScale{ 1.0f }, subtitleScale{ 1.0f };  // 1 = as designed
        f32 shake{ 1.0f };                             // of the camera, 0..1
        f32 vibration{ 1.0f };                         // T26.13: of gamepads, 0..1
        std::string voices;                            // T26.13: the language that is spoken; "": that of the texts
        [[nodiscard]] JsonValue toJson() const;
        void fromJson(const JsonValue& json);          // what is missing keeps its value
    };

    class GameScreens : NonCopyable
    {
    public:
        explicit GameScreens(GameSession& session);
        ~GameScreens();

        achui::Screens screens;
        Facts settings;
        bool showHud{ true };  // --no-hud

        // The program's: what the menu changes. Null: it has none to change.
        render::RenderSettings* graphics{ nullptr };
        bool* vsync{ nullptr };
        PlayerOptions options;               // T25.10
        bool hasWindow{ false };             // options.fullscreen is asked for by the program
        std::filesystem::path settingsFile;  // empty: nothing is kept. controls.json lies next to it
        // T26.9: films over the whole screen. The game stands still and everything else waits until the last one is over.
        render::LivePictures* live{ nullptr };
        bool playFilm(const std::string& path, bool canSkip = true);
        void stopFilm();             // and those that wait
        [[nodiscard]] bool showsFilm() const noexcept { return !m_films.empty(); }
        void setUpload(std::function<void(ui::Font&)> upload);
        // The player's choices of an earlier run. False: there are none yet.
        static bool loadSettings(const std::filesystem::path& file, render::RenderSettings& graphics, bool& vsync, std::optional<render::QualityPreset>& preset, PlayerOptions* options = nullptr);
        void chooseLanguage(const std::string& code);
        [[nodiscard]] const std::vector<std::string>& spokenLanguages() const noexcept { return m_spoken; }  // T26.13: that the game has voices in; the first is the one it was written in
        void applyOptions();                 // language, sound, camera: after they were changed from outside
        // T25.10: a line at the lower edge, unless the player does not want them. Sounds bring their own.
        void subtitle(std::string text, f32 seconds, std::string speaker = {}, u64 playing = 0);
        [[nodiscard]] static std::span<const char* const> ownTexts() noexcept;  // that come from here and not from a file: for translators
        std::optional<render::QualityPreset> preset;  // the last one chosen; single switches come on top
        void loadControls();

        void begin(const GameSystems& systems);  // a level begins: only the HUD is open
        void end();

        struct Frame
        {
            const platform::InputState* input{ nullptr };
            f32 x{ 0 }, y{ 0 }, width{ 1280 }, height{ 720 }, dpiScale{ 1.0f }, dt{ 0.0f }, gpuMs{ 0.0f };
            achui::Camera camera;
            std::vector<achui::Camera> more;  // T25.7
            bool escapeOpensMenu{ true };
        };
        // Once per frame, also while the game stands still.
        void update(const Frame& frame);
        void draw(ui::Context& ui);

        void openMenu(i32 page = 0);
        void closeMenu();
        [[nodiscard]] bool pausesGame() const noexcept { return screens.pausesGame() || showsFilm(); }
        [[nodiscard]] bool takesInput() const noexcept { return screens.takesInput() || m_holds || showsFilm(); }  // then the game gets none
        [[nodiscard]] bool showsMouse() const noexcept { return screens.showsMouse() && !showsFilm(); }
        [[nodiscard]] bool waitsForKey() const noexcept { return !m_waiting.action.empty(); }
        [[nodiscard]] bool takeGraphicsChange() noexcept { return std::exchange(m_graphicsChanged, false); }
        // On the processor, on average: what is worked out and what is drawn; and how much is open now.
        [[nodiscard]] std::string report() const;

        void act(const std::string& action);  // what a widget's event asks for; the interface does close, set, toggle and play itself

        void showSettings(Facts& into) const;  // as they are now; the editor of interfaces shows them too

    private:
        std::vector<std::string> m_spoken;  // codes, as of the last applyOptions()
        void takeSettings();   // and what the player changed back
        void listControls();
        void listSaves();
        void takeKey(const platform::InputState& input);
        void store(bool now);
        void showSubtitles(f32 dt);
        void stepFilm(const platform::InputState* input);
        struct FilmCall { std::string path; bool canSkip{ true }; };
        std::vector<FilmCall> m_films;     // the first one is on the screen
        bool m_skipHeld{ true };
        Frame m_where;
        [[nodiscard]] std::vector<std::string> buses() const;
        struct Line { std::string speaker, text; f32 from{ 0.0f }, until{ 0.0f }; u64 playing{ 0 }; };
        std::vector<Line> m_lines;
        std::string m_shownLines;
        f32 m_lineTime{ 0.0f };
        u32 m_language{ 0 };

        GameSession& m_session;
        const GameSystems* m_systems{ nullptr };
        std::function<void(ui::Font&)> m_upload;
        std::unique_ptr<achui::Fonts> m_fonts;
        struct Waiting { std::string action; usize way{ 0 }; bool pad{ false }, armed{ false }; } m_waiting;
        std::string m_note, m_trouble;
        f32 m_gpuMs{ 0 };
        f64 m_updateMs{ 0 }, m_drawMs{ 0 };
        u64 m_frames{ 0 };
        u32 m_savedSeen{ ~0u };
        bool m_holds{ false }, m_reading{ false };  // T24.3: a cutscene plays; the key for the next line is down
        bool m_warm{ false }, m_escape{ false }, m_active{ false }, m_graphicsChanged{ false }, m_graphicsDirty{ false }, m_controlsDirty{ false };
    };
}
