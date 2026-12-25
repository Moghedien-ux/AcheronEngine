#include <Acheron/Game/GameProject.h>
#include <Acheron/Core/JsonWriter.h>
#include <Acheron/Core/Logger.h>
#include <algorithm>
#include <fstream>
#include <iterator>

namespace acheron::game
{
    JsonValue GameProject::toJson() const
    {
        JsonValue::Object o = m_other.asObject();
        JsonValue::Array l;
        for (const std::string& s : levels) l.emplace_back(s);
        JsonValue::Array f;
        for (const std::string& s : films) f.emplace_back(s);
        o["format"]      = "AcheronGame";
        o["name"]        = name;
        o["version"]     = version;
        o["playerSaves"] = playerSaves;
        o["hud"]         = hud;
        o["menu"]        = menu;
        o["language"]    = language;
        o["start"]       = start;
        o["levels"]      = JsonValue(std::move(l));
        o["films"]       = JsonValue(std::move(f));
        JsonValue::Array a;
        for (const AddOn& one : addOns)
        {
            JsonValue::Array in;
            for (const std::string& s : one.levels) in.emplace_back(s);
            a.push_back(JsonValue(JsonValue::Object{ { "name", one.name }, { "levels", JsonValue(std::move(in)) } }));
        }
        if (!a.empty() || !m_other["addOns"].isNull()) o["addOns"] = JsonValue(std::move(a));
        o["facts"]       = facts;
        o["actions"]     = input.toJson();
        o["physics"]     = physics.toJson();
        return JsonValue(std::move(o));
    }

    void GameProject::fromJson(const JsonValue& json)
    {
        m_other = json;
        if (json["name"].isString()) name = json["name"].asString();
        version     = (std::max)(1u, json["version"].asUint(version));
        playerSaves = json["playerSaves"].asBool(playerSaves);
        if (json["hud"].isString()) hud = json["hud"].asString();
        if (json["menu"].isString()) menu = json["menu"].asString();
        if (json["start"].isString()) start = json["start"].asString();
        if (!json["language"].asString().empty()) language = json["language"].asString();
        if (json["levels"].isArray())
        {
            levels.clear();
            for (const JsonValue& l : json["levels"].asArray()) if (!l.asString().empty()) levels.push_back(l.asString());
        }
        if (json["films"].isArray())
        {
            films.clear();
            for (const JsonValue& f : json["films"].asArray()) if (!f.asString().empty()) films.push_back(f.asString());
        }
        if (json["addOns"].isArray())
        {
            addOns.clear();
            for (const JsonValue& a : json["addOns"].asArray())
            {
                AddOn& one = addOns.emplace_back();
                one.name = a["name"].asString();
                for (const JsonValue& l : a["levels"].asArray()) if (!l.asString().empty()) one.levels.push_back(l.asString());
            }
        }
        if (json["facts"].isArray()) facts = json["facts"];
        (void)input.fromJson(json["actions"]);
        physics.fromJson(json["physics"]);
    }

    bool GameProject::load(const std::filesystem::path& file)
    {
        std::ifstream f(file, std::ios::binary);
        if (!f) return false;
        const std::string text{ std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>() };
        const auto json = JsonValue::parse(text);
        if (!json || (*json)["format"].asString() != "AcheronGame")
        {
            ACH_LOG_ERROR("Game", "'{}' cannot be read: {}", file.string(), json ? "it is no game project" : json.error());
            return false;
        }
        fromJson(*json);
        return true;
    }

    bool GameProject::save(const std::filesystem::path& file) const
    {
        std::ofstream f(file, std::ios::binary | std::ios::trunc);
        f << json::write(toJson(), true);
        f.flush();
        if (!f) ACH_LOG_ERROR("Game", "Cannot write '{}'.", file.string());
        return static_cast<bool>(f);
    }
}
