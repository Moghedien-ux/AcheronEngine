#pragma once
// T26.15: the map of a level. A World Map entity says which picture lies where; players uncover it by being there; Map Marks are what it
// shows besides. The Map widget of an interface (UI/Interface.h) draws it, the Studio takes the picture (Editor/MapMaker.h).
#include <Acheron/World/Components.h>
#include <span>
#include <string>
#include <vector>

namespace acheron::world
{
    class Scene;

    // The map a place lies in: of several the smallest one, so that a house or a cave can have one of its own. Null: there is none here;
    // with `any` the largest of the level then.
    [[nodiscard]] ecs::EntityId mapAt(const Scene& scene, const DVec3& at, bool any = true);

    // Where on the picture: (0, 0) its north-west corner, x to the east (+x), y to the south (-z).
    [[nodiscard]] Vec2 mapPlace(const WorldMapComponent& map, const DVec3& centre, f64 x, f64 z);

    // How well a place is known, 0 or 1 and in between at the rim. A map that hides nothing: 1.
    [[nodiscard]] f32 mapKnown(const WorldMapComponent& map, Vec2 place);
    [[nodiscard]] f32 mapShareSeen(const WorldMapComponent& map);  // 0..1

    // True: there is something new. Radius 0: as far as the map says.
    bool uncoverMap(Scene& scene, const DVec3& at, f32 radius = 0.0f);
    // Once per step of the game: around every player.
    void updateMaps(Scene& scene);

    // "0,12,3,...": how many cells in turns not seen and seen, row by row. Empty: nothing seen.
    [[nodiscard]] std::string writeSeen(const WorldMapComponent& map);
    void readSeen(WorldMapComponent& map, std::string_view text);

    [[nodiscard]] std::string checkWorldMap();  // self-test: empty = passed
}
