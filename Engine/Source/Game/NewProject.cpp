#include <Acheron/Game/NewProject.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Game/GameProject.h>
#include <algorithm>
#include <fstream>
#include <iterator>

namespace acheron::game
{
    namespace fs = std::filesystem;
    namespace
    {
        std::optional<JsonValue> readJson(const fs::path& file)
        {
            std::ifstream f(file, std::ios::binary);
            if (!f) return std::nullopt;
            auto j = JsonValue::parse(std::string{ std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>() });
            if (!j) { ACH_LOG_WARN("Project", "'{}': {}", file.string(), j.error()); return std::nullopt; }
            return std::move(*j);
        }
        bool inside(const std::string& path)  // of the folder it is laid into
        {
            const fs::path p(path);
            return !path.empty() && p.is_relative() && !p.has_root_name() && !path.contains("..");
        }
    }

    bool isProject(const fs::path& folder) { std::error_code ec; return fs::exists(folder / "Content/Game.achgame", ec); }

    std::vector<StartingPoint> startingPoints(const fs::path& engine)
    {
        std::vector<StartingPoint> out;
        std::error_code ec;
        for (auto it = fs::directory_iterator(engine / "Templates", ec); !ec && it != fs::directory_iterator(); it.increment(ec))
        {
            const auto j = readJson(it->path() / "Template.json");
            if (!j || (*j)["format"].asString() != "AcheronTemplate") continue;
            StartingPoint s;
            s.folder      = it->path().filename().string();
            s.name        = (*j)["name"].isString() ? (*j)["name"].asString() : s.folder;
            s.description = (*j)["description"].asString();
            s.start       = (*j)["start"].asString();
            s.hud         = (*j)["hud"].asString();
            s.order       = static_cast<i32>((*j)["order"].asNumber(100));
            for (const JsonValue& t : (*j)["takes"].asArray())
            {
                StartingPoint::Take take{ t.isString() ? t.asString() : t["from"].asString(), t.isString() ? t.asString() : t["to"].asString() };
                if (inside(take.from) && inside(take.to)) s.takes.push_back(std::move(take));
                else ACH_LOG_WARN("Project", "{}: '{}' leaves the project", s.folder, take.from);
            }
            out.push_back(std::move(s));
        }
        std::sort(out.begin(), out.end(), [](const StartingPoint& a, const StartingPoint& b) { return a.order != b.order ? a.order < b.order : a.name < b.name; });
        return out;
    }

    fs::path createProject(const fs::path& engine, const StartingPoint& from, const fs::path& parent, const std::string& name, std::string& error)
    {
        error.clear();
        if (name.empty() || name.find_first_of("\\/:*?\"<>|") != std::string::npos || name.front() == ' ' || name.back() == ' ' || name.back() == '.') { error = "This name cannot be a folder."; return {}; }
        std::error_code ec;
        const fs::path folder = parent / fs::path(std::u8string(name.begin(), name.end()));
        if (parent.empty() || !parent.is_absolute()) { error = "Choose a folder for it."; return {}; }
        if (fs::exists(folder, ec) && !fs::is_empty(folder, ec)) { error = "There is something in this folder already."; return {}; }
        fs::create_directories(folder / "Content/Scenes", ec);
        if (ec) { error = "The folder cannot be made: " + ec.message(); return {}; }

        for (const StartingPoint::Take& t : from.takes)
        {
            const fs::path to = folder / t.to;
            fs::create_directories(to.parent_path(), ec);
            fs::copy(engine / t.from, to, fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
            if (ec) { error = std::format("'{}' cannot be copied: {}", t.from, ec.message()); return {}; }
        }
        const fs::path own = engine / "Templates" / from.folder;
        for (auto it = fs::directory_iterator(own, ec); !ec && it != fs::directory_iterator(); it.increment(ec))
        {
            if (it->path().filename() == "Template.json") continue;
            std::error_code wrong;
            fs::copy(it->path(), folder / it->path().filename(), fs::copy_options::recursive | fs::copy_options::overwrite_existing, wrong);
            if (wrong) { error = std::format("'{}' cannot be copied: {}", it->path().string(), wrong.message()); return {}; }
        }

        GameProject p;
        (void)p.load(isProject(folder) ? folder / "Content/Game.achgame" : engine / "Content/Game.achgame");  // its actions
        p.name  = name;
        p.start = from.start;
        p.hud   = from.hud;
        p.levels.clear();
        if (!isProject(folder)) p.facts = JsonValue(JsonValue::Array{});
        if (!p.save(folder / "Content/Game.achgame")) { error = "The project file cannot be written."; return {}; }
        if (std::ofstream f(folder / ".gitignore", std::ios::binary); f) f << "Saved/\n";
        ACH_LOG_INFO("Project", "'{}' made from '{}' in {}", name, from.name, folder.string());
        return folder;
    }

    std::string checkNewProject(const fs::path& engine, const fs::path& folder, std::string& report)
    {
        const std::vector<StartingPoint> all = startingPoints(engine);
        if (all.size() < 5) return std::format("{} starting points instead of 5", all.size());
        std::string error;
        std::error_code ec;
        if (!createProject(engine, all[0], folder, "a/b", error).empty() || error.empty()) return "a project with a wrong name is made";
        if (!createProject(engine, all[0], "somewhere", "Game", error).empty()) return "a project without a place is made";
        usize files = 0;
        for (const StartingPoint& s : all)
        {
            const fs::path made = createProject(engine, s, folder, "Of " + s.folder, error);
            if (made.empty()) return s.name + ": " + error;
            GameProject p;
            if (!isProject(made) || !p.load(made / "Content/Game.achgame") || p.name != "Of " + s.folder || p.start != s.start || p.input.actions().empty()) return s.name + ": its project file is wrong";
            const auto scene = readJson(made / p.start);
            if (!scene || (*scene)["entities"].asArray().empty()) return s.name + ": there is no scene to start with";
            // Whatever a file names has to be there, too.
            for (auto it = fs::recursive_directory_iterator(made, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
            {
                if (!it->is_regular_file(ec)) continue;
                ++files;
                const std::string end = it->path().extension().string();
                if (end != ".achscene" && end != ".achclass" && end != ".achgraph" && end != ".achsprite" && end != ".achui" && end != ".achsound") continue;
                std::ifstream f(it->path(), std::ios::binary);
                const std::string text{ std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>() };
                for (usize at = text.find("\"Content/"); at != std::string::npos; at = text.find("\"Content/", at + 1))
                    if (const std::string path = text.substr(at + 1, text.find('"', at + 1) - at - 1); !fs::exists(made / path, ec)) return std::format("{}: {} names {}, which is not there", s.name, it->path().filename().string(), path);
            }
            if (!createProject(engine, s, folder, "Of " + s.folder, error).empty()) return "a project is made over another one";
        }
        report = std::format("{} starting points, {} files", all.size(), files);
        return {};
    }
}
