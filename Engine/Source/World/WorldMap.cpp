#include <Acheron/World/WorldMap.h>

#include <Acheron/World/Scene.h>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>

namespace acheron::world
{
    namespace
    {
        constexpr u32 kMostCells = 512;  // a side

        void fit(WorldMapComponent& m)
        {
            const f32 cell = std::clamp(m.cell, 1.0f, 1000.0f);
            const auto count = [&](f32 metres) { return std::clamp(static_cast<u32>(std::ceil((std::max)(metres, 1.0f) / cell)), 1u, kMostCells); };
            const u32 c = count(m.size.x), r = count(m.size.z);
            if (c == m.columns && r == m.rows && m.seen.size() == static_cast<usize>(c) * r) return;
            m.columns = c; m.rows = r;
            m.seen.assign(static_cast<usize>(c) * r, 0);
            m.seenCount = 0;
        }

        bool uncover(WorldMapComponent& m, const DVec3& centre, const DVec3& at, f32 radius)
        {
            fit(m);
            const f32 w = (std::max)(m.size.x, 1.0f) / static_cast<f32>(m.columns), h = (std::max)(m.size.z, 1.0f) / static_cast<f32>(m.rows);
            const Vec2 p = mapPlace(m, centre, at.x, at.z);
            const f32 x = p.x * static_cast<f32>(m.columns), y = p.y * static_cast<f32>(m.rows);  // in cells
            const auto from = [](f32 v) { return static_cast<i32>(std::floor(v)); };
            const i32 x0 = (std::max)(from(x - radius / w), 0), x1 = (std::min)(from(x + radius / w), static_cast<i32>(m.columns) - 1);
            const i32 y0 = (std::max)(from(y - radius / h), 0), y1 = (std::min)(from(y + radius / h), static_cast<i32>(m.rows) - 1);
            bool news = false;
            for (i32 j = y0; j <= y1; ++j)
                for (i32 i = x0; i <= x1; ++i)
                {
                    const f32 dx = (static_cast<f32>(i) + 0.5f - x) * w, dy = (static_cast<f32>(j) + 0.5f - y) * h;
                    const bool here = i == from(x) && j == from(y);
                    if (!here && dx * dx + dy * dy > radius * radius) continue;
                    u8& s = m.seen[static_cast<usize>(j) * m.columns + static_cast<usize>(i)];
                    if (s) continue;
                    s = 1;
                    ++m.seenCount;
                    news = true;
                }
            return news;
        }

        [[nodiscard]] bool holds(const WorldMapComponent& m, const DVec3& centre, const DVec3& at)
        {
            return std::abs(at.x - centre.x) * 2.0 <= m.size.x && std::abs(at.z - centre.z) * 2.0 <= m.size.z && (m.size.y <= 0.0f || std::abs(at.y - centre.y) * 2.0 <= m.size.y);
        }
    }

    ecs::EntityId mapAt(const Scene& scene, const DVec3& at, bool any)
    {
        ecs::EntityId best = ecs::kNullEntity, largest = ecs::kNullEntity;
        f32 small = 1e30f, large = -1.0f;
        const_cast<ecs::Registry&>(scene.registry()).each<WorldMapComponent, TransformComponent>([&](ecs::EntityId e, WorldMapComponent& m, TransformComponent& t) {
            if (!m.enabled) return;
            const f32 area = m.size.x * m.size.z;
            if (area > large) { large = area; largest = e; }
            if (area < small && holds(m, t.worldPosition, at)) { small = area; best = e; }
        });
        return best != ecs::kNullEntity || !any ? best : largest;
    }

    Vec2 mapPlace(const WorldMapComponent& map, const DVec3& centre, f64 x, f64 z)
    {
        return { static_cast<f32>((x - centre.x) / (std::max)(map.size.x, 1.0f)) + 0.5f, 0.5f - static_cast<f32>((z - centre.z) / (std::max)(map.size.z, 1.0f)) };
    }

    f32 mapKnown(const WorldMapComponent& map, Vec2 place)
    {
        if (!map.hideUnseen) return 1.0f;
        if (map.seen.empty() || map.columns == 0 || map.rows == 0) return 0.0f;
        const f32 x = place.x * static_cast<f32>(map.columns) - 0.5f, y = place.y * static_cast<f32>(map.rows) - 0.5f;
        const i32 i = static_cast<i32>(std::floor(x)), j = static_cast<i32>(std::floor(y));
        const f32 fx = x - static_cast<f32>(i), fy = y - static_cast<f32>(j);
        const auto at = [&](i32 a, i32 b) {
            const usize c = static_cast<usize>(std::clamp(a, 0, static_cast<i32>(map.columns) - 1)), r = static_cast<usize>(std::clamp(b, 0, static_cast<i32>(map.rows) - 1));
            return map.seen[r * map.columns + c] ? 1.0f : 0.0f;
        };
        return (at(i, j) * (1 - fx) + at(i + 1, j) * fx) * (1 - fy) + (at(i, j + 1) * (1 - fx) + at(i + 1, j + 1) * fx) * fy;
    }

    f32 mapShareSeen(const WorldMapComponent& map)
    {
        if (!map.hideUnseen) return 1.0f;
        return map.seen.empty() ? 0.0f : static_cast<f32>(map.seenCount) / static_cast<f32>(map.seen.size());
    }

    bool uncoverMap(Scene& scene, const DVec3& at, f32 radius)
    {
        bool news = false;
        scene.registry().each<WorldMapComponent, TransformComponent>([&](ecs::EntityId, WorldMapComponent& m, TransformComponent& t) {
            const f32 r = std::clamp(radius > 0.0f ? radius : m.seeRadius, 0.0f, 1.0e5f);
            if (m.enabled && m.hideUnseen && holds(m, t.worldPosition, at)) news |= uncover(m, t.worldPosition, at, r);
        });
        return news;
    }

    void updateMaps(Scene& scene)
    {
        ecs::Registry& reg = scene.registry();
        bool any = false;
        reg.each<WorldMapComponent>([&](ecs::EntityId, WorldMapComponent& m) { any |= m.enabled && m.hideUnseen; });
        if (!any) return;
        reg.each<CharacterControllerComponent, TransformComponent>([&](ecs::EntityId, CharacterControllerComponent& c, TransformComponent& t) { if (c.enablePlayerInput) (void)uncoverMap(scene, t.worldPosition); });
    }

    std::string writeSeen(const WorldMapComponent& map)
    {
        if (map.seenCount == 0) return {};
        std::string out = std::format("{}x{}:", map.columns, map.rows);
        u8 now = 0;
        usize run = 0;
        for (const u8 s : map.seen)
        {
            if ((s != 0) == (now != 0)) { ++run; continue; }
            out += std::format("{},", run);
            now = s;
            run = 1;
        }
        out += std::to_string(run);
        return out;
    }

    void readSeen(WorldMapComponent& map, std::string_view text)
    {
        map.seen.clear();
        fit(map);
        const char* p = text.data();
        const char* const end = p + text.size();
        const auto number = [&](usize& v) { const auto r = std::from_chars(p, end, v); const bool ok = r.ec == std::errc{} && r.ptr != p; p = r.ptr; if (ok && p < end) ++p; return ok; };
        usize columns = 0, rows = 0, run = 0;
        if (!number(columns) || !number(rows) || columns == 0 || rows == 0 || columns > kMostCells || rows > kMostCells) return;
        std::vector<u8> was;
        was.reserve(columns * rows);
        for (u8 now = 0; was.size() < columns * rows && number(run); now ^= 1) was.insert(was.end(), (std::min)(run, columns * rows - was.size()), now);
        was.resize(columns * rows, 0);
        // The level has other cells by now: what was seen stays seen.
        for (u32 j = 0; j < map.rows; ++j)
            for (u32 i = 0; i < map.columns; ++i)
                if (was[static_cast<usize>(j) * rows / map.rows * columns + static_cast<usize>(i) * columns / map.columns]) { map.seen[static_cast<usize>(j) * map.columns + i] = 1; ++map.seenCount; }
    }

    std::string checkWorldMap()
    {
        Scene scene;
        ecs::Registry& reg = scene.registry();
        const auto map = [&](const char* name, const DVec3& at, const Vec3& size) -> ecs::EntityId {
            const ecs::EntityId e = scene.createEntity(name);
            scene.transform(e).position = at.toFloat();
            reg.emplace<WorldMapComponent>(e).size = size;
            return e;
        };
        const ecs::EntityId land = map("Land", { 100, 0, 200 }, { 1000, 0, 500 }), cellar = map("Cellar", { 100, -10, 200 }, { 40, 6, 40 });
        scene.updateTransforms();
        if (mapAt(scene, { 110, 0, 210 }) != land || mapAt(scene, { 110, -9, 210 }) != cellar) return "a place is on the wrong map";
        if (mapAt(scene, { 5000, 0, 0 }) != land || mapAt(scene, { 5000, 0, 0 }, false) != ecs::kNullEntity) return "outside of all maps";
        auto& m = reg.get<WorldMapComponent>(land);
        const DVec3 at = scene.transform(land).worldPosition;
        const Vec2 corner = mapPlace(m, at, -400, 450), middle = mapPlace(m, at, 100, 200);
        if (std::abs(corner.x) > 1e-5f || std::abs(corner.y) > 1e-5f || std::abs(middle.x - 0.5f) > 1e-5f || std::abs(middle.y - 0.5f) > 1e-5f) return "north-west is not at the upper left";
        if (mapKnown(m, middle) != 0.0f || mapShareSeen(m) != 0.0f) return "nothing was seen yet";

        const ecs::EntityId player = scene.createEntity("Player");
        reg.emplace<CharacterControllerComponent>(player);
        scene.transform(player).position = { 100, 0, 200 };
        scene.updateTransforms();
        updateMaps(scene);
        if (mapKnown(m, middle) < 1.0f) return "what is around the player stays hidden";
        if (mapKnown(m, mapPlace(m, at, 100 + m.seeRadius * 2.0, 200)) > 0.0f) return "more than the radius was uncovered";
        const f32 share = mapShareSeen(m), wanted = 3.14159f * m.seeRadius * m.seeRadius / (1000.0f * 500.0f);
        if (std::abs(share - wanted) > wanted * 0.2f) return std::format("{:.4f} of the map was seen and not {:.4f}", share, wanted);
        if (uncoverMap(scene, { 100, 0, 200 })) return "the same place is new again";
        if (!uncoverMap(scene, { -390, 0, 440 }, 25.0f) || mapKnown(m, { 0.02f, 0.03f }) < 0.5f) return "a corner was not uncovered";

        const std::string text = writeSeen(m);
        WorldMapComponent again;
        again.size = m.size; again.cell = m.cell;
        readSeen(again, text);
        if (again.seen != m.seen || again.seenCount != m.seenCount) return "what was seen is another after saving";
        again.cell = m.cell * 2.0f;
        readSeen(again, text);
        if (std::abs(mapShareSeen(again) - mapShareSeen(m)) > 0.4f * mapShareSeen(m)) return "a level with other cells forgets what was seen";
        for (const char* bad : { "", "x", "0x0:1", "9999999x4:1", "4x4:99999999,1,2", "4x4:-1" }) readSeen(again, bad);  // a damaged save
        m.hideUnseen = false;
        if (mapKnown(m, { 0.9f, 0.9f }) != 1.0f) return "a map that hides nothing hides something";
        return {};
    }
}
