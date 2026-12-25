#pragma once
// What scripts and logic can ask of the game they run in (T21.7). Everything happens after the frame, never in the middle of it.
#include <Acheron/ECS/Registry.h>
#include <Acheron/Game/Facts.h>
#include <string>
#include <utility>
#include <vector>

namespace acheron::game
{
    class GameServices
    {
    public:
        virtual ~GameServices() = default;
        // `asker` gets the message "gameSaved"(slot, worked) when the file is written.
        virtual void requestSave(std::string slot, std::string note, ecs::EntityId asker) = 0;
        virtual void requestLoad(std::string slot) = 0;
        virtual void requestLevel(std::string path) = 0;  // the level as it was left, or as it was made
        virtual void requestRestart() = 0;                // this level as it was made; the facts stay
        virtual void requestQuit() = 0;
        [[nodiscard]] virtual bool hasSave(const std::string& slot) const = 0;
        [[nodiscard]] virtual std::string level() const = 0;

        // Interfaces (T24.4): "Shop" is Content/Interface/Shop.achui. A new level closes them all.
        virtual bool showScreen(const std::string& name) = 0;  // false: there is no such file
        virtual void hideScreen(const std::string& name) = 0;
        [[nodiscard]] virtual bool isScreenOpen(const std::string& name) = 0;
        virtual bool playScreen(const std::string& name, const std::string& animation) = 0;
        virtual bool setScreenValue(const std::string& name, const std::string& parameter, FactValue value) = 0;  // "param.parameter" in it
        using ScreenRow = std::vector<std::pair<std::string, FactValue>>;
        virtual void setScreenList(const std::string& list, std::vector<ScreenRow> rows) = 0;  // for every list widget with this name

        // T25.10
        virtual void setLanguage(const std::string& code) = 0;  // the player's choice, kept like one of the menu
        virtual void subtitle(const std::string& text, f32 seconds, const std::string& speaker) = 0;

        // T26.9: a film over the whole screen; the game stands still until it is over. One after the other if there are several.
        virtual bool playFilm(const std::string& path, bool canSkip) = 0;   // false: it is no film
        virtual void stopFilm() = 0;
        [[nodiscard]] virtual bool filmPlaying(ecs::EntityId screen) = 0;   // of this screen in the world; none: over the whole one

        // A game on several computers (T25.8, Net/NetGame.h).
        virtual void requestHost() = 0;                     // the game goes on, others can come
        virtual void requestJoin(std::string address) = 0;  // the game here ends when the other one answers
        virtual void requestLeave() = 0;
        virtual void searchGames() = 0;                     // in this network; foundGames() in the next second
        [[nodiscard]] virtual std::vector<ScreenRow> foundGames() const = 0;   // address, name, level, players, most, ping
        [[nodiscard]] virtual std::vector<ScreenRow> networkPlayers() const = 0;  // number, name, ping
        [[nodiscard]] virtual std::string networkState() const = 0;  // "alone", "server", "asking", "loading", "playing"
        [[nodiscard]] virtual std::string networkError() const = 0;  // why it ended
        [[nodiscard]] virtual std::vector<ScreenRow> addOns() const = 0;  // T26.14: name, its first level
    };
}
