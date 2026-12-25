#pragma once
// Levels in pieces (T25.4). Docs/Gameplay/Phase25.md, section T25.4.
//   * A piece is a part of a level that comes and goes in a running game: a cell of a large world (World Cells) or another level
//     inside of this one (Level Part). Its document holds the entities and pictures of the large things in it, for when it is far.
//   * game::LevelStream loads and unloads pieces. Here is how they are made.
#include <Acheron/Core/Json.h>
#include <Acheron/World/Scene.h>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace acheron { class JobSystem; }
namespace acheron::content { class AssetDatabase; }

namespace acheron::world
{
    // On the topmost entities of a piece while they are in the scene. Not reflected: Scene does not save entities that have it.
    struct StreamedComponent
    {
        u64 part{ 0 };
        bool arriving{ false };  // not everything of its piece is there: logic does not start yet
        bool picture{ false };   // stands for something that is far away: no logic, no collider
    };

    struct LevelCell { i32 x{ 0 }, z{ 0 }; std::shared_ptr<const JsonValue> piece; };  // piece: null when it lies in a file
    struct LevelPieces { JsonValue::Object document; std::vector<LevelCell> cells; };

    // The document of a level. With World Cells in it, what can come and go is in the cells and no longer in the document, which
    // has a list of them ("cells"). Play: without pictures of the rest. Part: whole, to be put into another level.
    enum class CutFor : u8 { Package, Play, Part };
    [[nodiscard]] LevelPieces cutLevel(const Scene& scene, const content::AssetDatabase& assets, CutFor use, JobSystem* jobs = nullptr);
    [[nodiscard]] std::string cellPath(const std::string& level, i32 x, i32 z);
    [[nodiscard]] i32 cellOf(f64 at, f32 size) noexcept;
    // Belongs to no cell: the sky, terrain, players, cameras, managers without a place, and what is much larger than a cell.
    [[nodiscard]] bool staysLoaded(const Scene& scene, const content::AssetDatabase& assets, EntityId root, f32 cellSize);

    // What is left to see of it from far away, or nothing: { "size", "entity" }. In the place where it is now.
    [[nodiscard]] std::optional<JsonValue> pictureOf(const Scene& scene, const content::AssetDatabase& assets, EntityId root, f32 atLeast);
    [[nodiscard]] bool boundsOf(const Scene& scene, const content::AssetDatabase& assets, EntityId root, DVec3& low, DVec3& high);

    // A level as a part of another one: moved to its place, with uuids of its own (the same ones each time for the same `part`).
    struct PartPlace { DVec3 position{}; Quat rotation{}; f32 scale{ 1.0f }; u64 part{ 0 }; bool skipSky{ true }; };
    [[nodiscard]] JsonValue placedLevel(const JsonValue& document, const PartPlace& place);
    [[nodiscard]] u64 uuidInPart(u64 uuid, u64 part) noexcept;

    [[nodiscard]] std::vector<std::string> levelsInside(const Scene& scene);  // the paths its Level Parts name, each once
}
