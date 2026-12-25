#pragma once
// Making a project of its own (T25.10): a folder that holds the content of one game. The Studio opens it with --project <folder>.
// A starting point is a folder of Templates/ with a Template.json, so a studio can add its own:
//   { "format": "AcheronTemplate", "name": "Third Person", "description": "...", "order": 1, "start": "Content/Scenes/Start.achscene",
//     "hud": "Hud", "takes": [ "Content/Interface", "Content/Classes/Library", { "from": "Content/Scenes/SideView.achscene", "to": "Content/Scenes/Start.achscene" } ] }
// What it takes is copied from the engine, then everything else in the template's folder is laid over it.
#include <Acheron/Core/Json.h>
#include <Acheron/Core/Types.h>
#include <filesystem>
#include <string>
#include <vector>

namespace acheron::game
{
    struct StartingPoint
    {
        std::string folder, name, description, start, hud;
        struct Take { std::string from, to; };
        std::vector<Take> takes;
        i32 order{ 100 };
    };
    [[nodiscard]] std::vector<StartingPoint> startingPoints(const std::filesystem::path& engine);  // the folder that has Content and Templates
    // `parent`/`name` must not exist or be empty. The folder of the project, or empty with the reason in `error`.
    [[nodiscard]] std::filesystem::path createProject(const std::filesystem::path& engine, const StartingPoint& from, const std::filesystem::path& parent, const std::string& name, std::string& error);
    [[nodiscard]] bool isProject(const std::filesystem::path& folder);  // has a Content/Game.achgame
    [[nodiscard]] std::string checkNewProject(const std::filesystem::path& engine, const std::filesystem::path& folder, std::string& report);  // self-test, empty = passed
}
