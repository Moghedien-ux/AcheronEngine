#include <Acheron/Gameplay/SaveGameManager.h>
#include <Acheron/Core/Json.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/ECS/Components.h>
#include <Acheron/Scene/Scene.h>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace acheron
{
    namespace
    {
        std::string escapeJson(const std::string& s)
        {
            std::string out;
            out.reserve(s.size() + 4);
            for (const char c : s)
            {
                if (c == '"')       out += "\\\"";
                else if (c == '\\') out += "\\\\";
                else if (c == '\n') out += "\\n";
                else if (c == '\r') out += "\\r";
                else                out.push_back(c);
            }
            return out;
        }

        ecs::EntityId findPlayerEntity(const Scene& scene)
        {
            const auto& reg = scene.registry();
            ecs::EntityId fallback = ecs::kNullEntity;
            for (const auto e : reg.entities())
            {
                const auto* tag = reg.tryGet<ecs::TagComponent>(e);
                if (!tag || !tag->active) continue;
                if (tag->tag == "Player" || tag->tag == "Sentinel" || tag->name.find("Sentinel") != std::string::npos)
                    return e;
                if (!fallback.isValid() && reg.has<ecs::InventoryComponent>(e))
                    fallback = e;
            }
            return fallback;
        }
    }

    Result<SaveGameData> SaveGameManager::captureFromScene(const Scene& scene, i32 currentScore)
    {
        SaveGameData data{};
        data.sceneName = scene.name();
        data.score     = currentScore;

        const auto& reg = scene.registry();
        const ecs::EntityId player = findPlayerEntity(scene);
        if (player.isValid())
        {
            if (const auto* tr = reg.tryGet<ecs::TransformComponent>(player))
            {
                data.playerPosition = tr->position;
                data.playerYaw      = tr->rotation.toEulerRadians().y;
            }
            if (const auto* cs = reg.tryGet<ecs::CombatStatsComponent>(player))
            {
                data.hp      = cs->hp;
                data.maxHp   = cs->maxHp;
                data.stamina = cs->stamina;
            }
            if (const auto* inv = reg.tryGet<ecs::InventoryComponent>(player))
            {
                data.inventory = inv->items;
            }
        }

        reg.each<ecs::TagComponent, ecs::InteractableComponent>(
            [&](ecs::EntityId, const auto& tag, const auto& ic) {
                if (ic.used) data.usedInteractables.push_back(tag.name);
            });

        reg.each<ecs::TagComponent, ecs::TriggerVolumeComponent>(
            [&](ecs::EntityId, const auto& tag, const auto& tv) {
                if (tv.triggered) data.triggeredVolumes.push_back(tag.name);
            });

        reg.each<ecs::TagComponent, ecs::TransformComponent>(
            [&](ecs::EntityId, const auto& tag, const auto& tr) {
                if (tag.tag == "DoorOpen" || (tag.name.find("Gate") != std::string::npos && tr.position.y > 4.5f))
                    data.openedDoors.push_back(tag.name);
            });

        return data;
    }

    Result<void> SaveGameManager::applyToScene(const SaveGameData& data, Scene& scene, i32* outScore)
    {
        auto& reg = scene.registry();
        const ecs::EntityId player = findPlayerEntity(scene);
        if (player.isValid())
        {
            if (auto* tr = reg.tryGet<ecs::TransformComponent>(player))
            {
                tr->position = data.playerPosition;
                tr->rotation = Quat::fromAxisAngle(Vec3::unitY(), data.playerYaw);
            }
            if (auto* cs = reg.tryGet<ecs::CombatStatsComponent>(player))
            {
                cs->hp      = std::clamp(data.hp, 1.0f, (std::max)(1.0f, data.maxHp));
                cs->maxHp   = (std::max)(1.0f, data.maxHp);
                cs->stamina = std::clamp(data.stamina, 0.0f, cs->maxStamina);
            }
            if (auto* inv = reg.tryGet<ecs::InventoryComponent>(player))
            {
                inv->items = data.inventory;
            }
        }

        auto containsStr = [](const std::vector<std::string>& list, const std::string& v) {
            return std::find(list.begin(), list.end(), v) != list.end();
        };

        reg.each<ecs::TagComponent, ecs::InteractableComponent>(
            [&](ecs::EntityId e, auto& tag, auto& ic) {
                ic.used = containsStr(data.usedInteractables, tag.name);
                if (ic.used && ic.action == ecs::InteractActionKind::CollectItem)
                {
                    if (auto* mr = reg.tryGet<ecs::MeshRendererComponent>(e)) mr->visible = false;
                }
            });

        reg.each<ecs::TagComponent, ecs::TriggerVolumeComponent>(
            [&](ecs::EntityId, auto& tag, auto& tv) {
                tv.triggered = containsStr(data.triggeredVolumes, tag.name);
            });

        for (const auto& doorName : data.openedDoors)
        {
            const ecs::EntityId d = scene.findEntityByName(doorName);
            if (d.isValid())
            {
                if (auto* tr = reg.tryGet<ecs::TransformComponent>(d)) tr->position.y = (std::max)(tr->position.y, 6.2f);
                if (auto* t = reg.tryGet<ecs::TagComponent>(d)) t->tag = "DoorOpen";
            }
        }

        scene.updateWorldTransforms();
        if (outScore) *outScore = data.score;
        return {};
    }

    Result<void> SaveGameManager::saveToFile(const std::string& path, const Scene& scene, i32 currentScore)
    {
        auto cap = captureFromScene(scene, currentScore);
        if (!cap) return std::unexpected(cap.error());
        const SaveGameData& d = *cap;

        std::ostringstream ss;
        ss << std::fixed << std::setprecision(4);
        ss << "{\n";
        ss << "  \"format\": \"AcheronSaveGame\",\n";
        ss << "  \"version\": 7,\n";
        ss << "  \"sceneName\": \"" << escapeJson(d.sceneName) << "\",\n";
        ss << "  \"score\": " << d.score << ",\n";
        ss << "  \"playerPos\": [" << d.playerPosition.x << ", " << d.playerPosition.y << ", " << d.playerPosition.z << "],\n";
        ss << "  \"playerYaw\": " << d.playerYaw << ",\n";
        ss << "  \"hp\": " << d.hp << ",\n";
        ss << "  \"maxHp\": " << d.maxHp << ",\n";
        ss << "  \"stamina\": " << d.stamina << ",\n";

        ss << "  \"inventory\": {";
        bool first = true;
        for (const auto& [k, v] : d.inventory)
        {
            if (!first) ss << ", ";
            first = false;
            ss << "\"" << escapeJson(k) << "\": " << v;
        }
        ss << "},\n";

        auto writeStrArray = [&](const char* key, const std::vector<std::string>& arr, bool comma) {
            ss << "  \"" << key << "\": [";
            for (usize i = 0; i < arr.size(); ++i)
            {
                if (i > 0) ss << ", ";
                ss << "\"" << escapeJson(arr[i]) << "\"";
            }
            ss << "]" << (comma ? ",\n" : "\n");
        };
        writeStrArray("usedInteractables", d.usedInteractables, true);
        writeStrArray("triggeredVolumes",  d.triggeredVolumes,  true);
        writeStrArray("openedDoors",       d.openedDoors,       false);
        ss << "}\n";

        std::error_code ec;
        const std::filesystem::path fp(path);
        if (fp.has_parent_path()) std::filesystem::create_directories(fp.parent_path(), ec);

        std::ofstream out(fp, std::ios::binary);
        if (!out.is_open()) return std::unexpected("Failed to open save file for writing: " + path);
        out << ss.str();
        ACH_LOG_INFO("SaveGame", "Saved realm state '{}' to '{}'.", d.sceneName, path);
        return {};
    }

    Result<SaveGameData> SaveGameManager::loadFromFile(const std::string& path, Scene& scene, i32* outScore)
    {
        std::ifstream in(path, std::ios::binary);
        if (!in.is_open()) return std::unexpected("Save file not found: " + path);
        const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());

        auto parsed = JsonValue::parse(text);
        if (!parsed) return std::unexpected("Failed to parse .achsave: " + parsed.error());
        const JsonValue& root = *parsed;

        SaveGameData d{};
        d.sceneName = root["sceneName"].asString();
        d.score     = root["score"].asInt(0);
        d.playerYaw = root["playerYaw"].asFloat(0.0f);
        d.hp        = root["hp"].asFloat(100.0f);
        d.maxHp     = root["maxHp"].asFloat(100.0f);
        d.stamina   = root["stamina"].asFloat(100.0f);

        const auto& p = root["playerPos"];
        if (p.isArray() && p.size() >= 3)
        {
            d.playerPosition = { p[0].asFloat(), p[1].asFloat(), p[2].asFloat() };
        }
        const auto& inv = root["inventory"];
        if (inv.isObject())
        {
            for (const auto& [k, v] : inv.asObject()) d.inventory[k] = v.asInt(0);
        }
        for (const auto& s : root["usedInteractables"].asArray()) d.usedInteractables.push_back(s.asString());
        for (const auto& s : root["triggeredVolumes"].asArray())  d.triggeredVolumes.push_back(s.asString());
        for (const auto& s : root["openedDoors"].asArray())       d.openedDoors.push_back(s.asString());

        auto res = applyToScene(d, scene, outScore);
        if (!res) return std::unexpected(res.error());
        ACH_LOG_INFO("SaveGame", "Loaded realm state '{}' from '{}'.", d.sceneName, path);
        return d;
    }
}
