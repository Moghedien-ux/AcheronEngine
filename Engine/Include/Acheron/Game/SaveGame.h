#pragma once
// Saved games (T21.7). Docs/Gameplay/Phase21.md, section T21.7.
//   * A save holds the facts and, for every level that was visited, the difference between the level as it is in the game's files
//     and as the player left it. A newer version of the level therefore still arrives in an old save.
//   * What running things know (variables and waiting handlers of scripts, velocities, health, actions) is saved next to it.
//   * File: one line of JSON with what a list of saves shows and a checksum, then the body. Written to a second file first; the
//     save before it stays as .bak and is used when the newer one is damaged.
#include <Acheron/Core/Json.h>
#include <Acheron/Core/Types.h>
#include <Acheron/ECS/Registry.h>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace acheron::world { class Scene; }
namespace acheron::content { class AssetDatabase; }

namespace acheron::game
{
    // ---- differences of JSON documents. Lists of objects with a "uuid" or "id" are compared element by element. ----
    [[nodiscard]] bool jsonEqual(const JsonValue& a, const JsonValue& b);
    [[nodiscard]] std::optional<JsonValue> jsonDifference(const JsonValue& from, const JsonValue& to);  // none: they are equal
    // On the document it was made from it gives exactly the other one. On another version: what is no longer there is left out.
    [[nodiscard]] JsonValue jsonApply(const JsonValue& to, const JsonValue& difference);

    // ---- what components know while they run and do not have as fields ----
    [[nodiscard]] JsonValue saveComponentState(const world::Scene& scene, const content::AssetDatabase& assets, const std::vector<ecs::EntityId>* only = nullptr);
    void loadComponentState(world::Scene& scene, const JsonValue& state);

    // ---- files ----
    inline constexpr u32 kSaveFormat = 1;
    struct SaveInfo
    {
        std::string slot, project, level, note;
        i64 savedAt{ 0 };        // seconds since 1970
        f64 playTime{ 0.0 };     // seconds
        u32 format{ kSaveFormat };
        u32 gameVersion{ 0 };    // GameProject::version of the game that wrote it
        bool fromBackup{ false };
        std::vector<std::string> needs;  // T26.14: add-ons whose levels were visited
    };
    [[nodiscard]] bool validSlot(std::string_view slot) noexcept;  // letters, digits, - and _
    // False with the reason in `error`.
    bool writeSave(const std::filesystem::path& folder, const SaveInfo& info, const JsonValue& body, std::string& error, u64* bytes = nullptr);
    bool readSave(const std::filesystem::path& folder, const std::string& slot, SaveInfo& info, JsonValue* body, std::string& error);
    [[nodiscard]] std::vector<SaveInfo> listSaves(const std::filesystem::path& folder);  // the newest first
    bool eraseSave(const std::filesystem::path& folder, const std::string& slot);
    [[nodiscard]] std::filesystem::path defaultSaveFolder(const std::string& project);  // in the user's "Saved Games"
}
