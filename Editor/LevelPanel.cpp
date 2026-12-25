// Levels inside of levels and large worlds in the editor (T25.4): previews of Level Parts, making a level of what is selected,
// the grid of World Cells, what a package needs, a demo and its check. Docs/Gameplay/Phase25.md.
#include "EditorApp.h"
#include <Acheron/Content/MaterialGraph.h>
#include <Acheron/Core/JsonWriter.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/World/Terrain.h>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>

namespace acheron::editor
{
    using namespace acheron::world;
    using ui::rgba;

    // The document of another level as this version writes it, with pictures of its large things. Kept until the file changes.
    std::shared_ptr<const JsonValue> EditorApp::levelPiece(const std::string& level)
    {
        LevelFile& f = m_levelFiles[level];
        if (f.made) return f.document;
        std::error_code ec;
        const std::filesystem::path file = levelFile(level);
        const auto time = std::filesystem::last_write_time(file, ec);
        if (ec) { f = {}; return nullptr; }
        if (f.document && f.time == time) return f.document;
        f = {};
        f.time = time;
        std::ifstream in(file, std::ios::binary);
        const auto json = JsonValue::parse(std::string{ std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() });
        if (!json) { ACH_LOG_WARN("Levels", "'{}': {}", level, json.error()); return nullptr; }
        // Its materials, but not over those that are open here.
        const auto fresh = [&](const JsonValue& list, auto&& known) {
            JsonValue::Array out;
            for (const JsonValue& v : list.asArray()) if (!known(content::AssetDatabase::idFromPath(v["path"].asString()))) out.push_back(v);
            return JsonValue(std::move(out));
        };
        content::deserializeMaterialGraphs(*m_assets, fresh((*json)["materialGraphs"], [&](u64 id) { return m_assets->materialGraph(id) != nullptr; }));
        m_assets->deserializeMaterials(fresh((*json)["materials"], [&](u64 id) { return m_assets->material(id) != nullptr; }));
        Scene scene;
        if (!scene.deserializeDocument(*json, &m_assets->resolver())) return nullptr;
        f.document = std::make_shared<const JsonValue>(JsonValue(cutLevel(scene, *m_assets, CutFor::Part, &m_jobs).document));
        return f.document;
    }

    void EditorApp::dropLevelPreviews()
    {
        std::vector<EntityId> gone;
        m_scene.registry().each<StreamedComponent>([&](EntityId e, const StreamedComponent&) { gone.push_back(e); });
        for (const EntityId e : gone) m_scene.destroyEntity(e);
        m_scene.registry().each<LevelPartComponent>([](EntityId, LevelPartComponent& p) { p.shown = 0; p.here = false; });
    }

    // Out of play mode the entities of a level part hang below it, so they move with it. They are not saved and not edited.
    void EditorApp::updateLevelPreviews()
    {
        if (m_playing || m_stage) return;
        ecs::Registry& reg = m_scene.registry();
        std::vector<EntityId> parts;
        const bool look = ++m_levelLook % 30 == 0;  // at the files
        reg.each<LevelPartComponent>([&](EntityId e, const LevelPartComponent& p) { if (look || p.shown == 0) parts.push_back(e); });
        for (const EntityId e : parts)
        {
            if (!m_scene.isValid(e)) continue;
            LevelPartComponent& p = reg.get<LevelPartComponent>(e);
            bool itself = p.level == levelPath();
            u32 depth = 0;
            for (EntityId q = m_scene.parentOf(e); m_scene.isValid(q); q = m_scene.parentOf(q))
                if (const auto* above = reg.tryGet<LevelPartComponent>(q)) { itself |= above->level == p.level; ++depth; }
            const std::shared_ptr<const JsonValue> document = itself || depth > 4 || p.level.empty() ? nullptr : levelPiece(p.level);
            const u64 now = 1 + 2 * reinterpret_cast<u64>(document.get()) + (p.skipSky ? 1 : 0);
            if (p.shown == now) continue;
            p.shown = now;
            const std::vector<EntityId> before = m_scene.childrenOf(e);
            for (const EntityId c : before) if (reg.has<StreamedComponent>(c)) m_scene.destroyEntity(c);
            if (!document) continue;
            PartPlace place;
            place.part    = m_scene.uuid(e);
            place.skipSky = reg.get<LevelPartComponent>(e).skipSky;
            const JsonValue placed = placedLevel(*document, place);
            for (const JsonValue& v : placed["entities"].asArray())
            {
                const EntityId c = m_scene.deserializeEntity(v, e, &m_assets->resolver(), false);
                if (m_scene.isValid(c)) reg.emplace<StreamedComponent>(c).part = place.part;
            }
            m_scene.updateTree(e);
        }
    }

    EntityId EditorApp::createLevelPart(const std::string& level, EntityId parent)
    {
        const std::string name = std::filesystem::path(level).stem().string();
        const EntityId e = m_scene.createEntity(name.empty() ? "Level Part" : name, parent);
        m_scene.registry().emplace<LevelPartComponent>(e).level = level;
        return e;
    }

    // What is selected becomes a level of its own, and a Level Part takes its place.
    bool EditorApp::levelOfSelection(const std::string& level)
    {
        const std::vector<EntityId> list = selection();
        if (list.empty() || m_stage || m_playing) return false;
        AABB box{};
        for (const EntityId e : list) if (const AABB b = boundsBelow(e); b.isValid()) box.expand(b); else box.expand(m_scene.transform(e).world.getTranslation());
        const DVec3 origin{ box.center().x, box.min.y, box.center().z };
        beginEdit("Level of Selection");
        JsonValue::Array entities;
        for (const EntityId e : list)
        {
            if (m_scene.isValid(m_scene.parentOf(e))) m_scene.setParent(e, ecs::kNullEntity, true);
            m_scene.transform(e).position -= origin;
            entities.push_back(m_scene.serializeEntity(e, &m_assets->resolver()));
            m_scene.transform(e).position += origin;
        }
        JsonValue::Object doc;
        doc["format"]         = "AcheronScene";
        doc["version"]        = 1;
        doc["entities"]       = JsonValue(std::move(entities));
        doc["materialGraphs"] = content::serializeMaterialGraphs(*m_assets);
        doc["materials"]      = m_assets->serializeMaterials();
        const std::filesystem::path file = levelFile(level);
        std::error_code ec;
        std::filesystem::create_directories(file.parent_path(), ec);
        std::ofstream f(file, std::ios::binary | std::ios::trunc);
        const std::string text = json::write(JsonValue(std::move(doc)), true);
        if (!f || !f.write(text.data(), static_cast<std::streamsize>(text.size()))) { notify(std::format("Cannot write {}", level)); return false; }
        f.close();
        for (const EntityId e : list) if (m_scene.isValid(e)) m_scene.destroyEntity(e);
        const EntityId part = createLevelPart(level);
        m_scene.transform(part).position = origin;
        m_scene.updateTransforms();
        select(part);
        notify(std::format("{} things are now {}", list.size(), level));
        return true;
    }

    std::string EditorApp::levelName(const std::string& file) const
    {
        std::error_code ec;
        const std::filesystem::path root = std::filesystem::weakly_canonical(m_assets->contentRoot(), ec);
        const std::filesystem::path in = std::filesystem::weakly_canonical(file, ec).lexically_relative(root);
        return in.empty() || *in.begin() == ".." ? std::filesystem::path(file).generic_string() : in.generic_string();
    }

    void EditorApp::drawLevelMenus(EntityId parent)
    {
        static constexpr wchar_t kFilter[] = L"Acheron scene (*.achscene)\0*.achscene\0All files\0*.*\0";
        if (!m_ui.beginSubMenu("Levels")) return;
        if (m_ui.menuItem("Level Part..."))
            if (auto file = m_window->openFileDialog(kFilter))
            {
                beginEdit("Create Level Part");
                const EntityId e = createLevelPart(levelName(*file), parent);
                if (!m_scene.isValid(parent)) placeNew(e);
                m_scene.updateTransforms();
                select(e);
            }
        if (m_ui.menuItem("Make a Level of the Selection...", {}, false, m_scene.isValid(m_selected) && !m_playing && !m_stage))
            if (auto file = m_window->saveFileDialog(kFilter, L"achscene")) (void)levelOfSelection(levelName(*file));
        m_ui.separator();
        bool has = false;
        m_scene.registry().each<WorldCellsComponent>([&](EntityId, const WorldCellsComponent&) { has = true; });
        if (m_ui.menuItem("World Cells (Large World)", {}, false, !has))
        {
            beginEdit("World Cells");
            const EntityId e = m_scene.createEntity("World Cells");
            m_scene.registry().emplace<WorldCellsComponent>(e);
            select(e);
        }
        m_ui.endSubMenu();
    }

    void EditorApp::drawLevelSection()
    {
        const auto* part = m_scene.registry().tryGet<LevelPartComponent>(m_selected);
        if (!part) return;
        const std::string level = part->level;
        if (m_playing) { m_ui.textDim(part->here ? "It is here" : "It is not loaded"); return; }
        const f32 w = (m_ui.availableWidth() - 4.0f) * 0.5f;
        if (m_ui.button("Choose Level...##part", { w, 0 }))
            if (auto file = m_window->openFileDialog(L"Acheron scene (*.achscene)\0*.achscene\0All files\0*.*\0"))
            {
                beginEdit("Level");
                m_scene.registry().get<LevelPartComponent>(m_selected).level = levelName(*file);
                m_scene.registry().get<LevelPartComponent>(m_selected).shown = 0;
            }
        m_ui.sameLine();
        if (m_ui.button("Open This Level##part", { w, 0 }) && !level.empty())
        {
            if (m_dirty) notify("Save this level first");
            else (void)loadScene(levelFile(level).string());
        }
        if (!level.empty() && !levelPiece(level)) m_ui.textDim("There is no such level");
    }

    void EditorApp::drawCellGrid()
    {
        const WorldCellsComponent* cells = nullptr;
        m_scene.registry().each<WorldCellsComponent>([&](EntityId, const WorldCellsComponent& c) { if (c.showGrid) cells = &c; });
        if (!cells) return;
        const DVec3 eye = m_viewports[0].camera.position;
        const f64 s = (std::max)(cells->cellSize, 1.0f);
        const i32 cx = cellOf(eye.x, cells->cellSize), cz = cellOf(eye.z, cells->cellSize);
        const i32 n = std::clamp(static_cast<i32>(cells->distance * 1.5f / cells->cellSize) + 1, 2, 12);
        const auto at = [&](i32 x, i32 z) {
            f32 h = 0.0f;
            Vec3 up;
            if (!sampleSceneTerrain(m_scene, x * s, z * s, h, up)) h = 0.0f;
            return Vec3{ static_cast<f32>(x * s), h + 0.15f, static_cast<f32>(z * s) };
        };
        for (i32 x = cx - n; x <= cx + n; ++x)
            for (i32 z = cz - n; z <= cz + n; ++z)
            {
                const LevelStream::CellState state = m_playing ? m_game->stream().cellState(x, z) : LevelStream::CellState::None;
                const u32 color = state == LevelStream::CellState::Here ? rgba(80, 235, 130, 220) : state == LevelStream::CellState::Moving ? rgba(255, 210, 70, 220) :
                                  state == LevelStream::CellState::Away ? rgba(80, 175, 255, 160) : rgba(150, 150, 160, 90);
                const f32 in = static_cast<f32>(s) * 0.01f;
                const Vec3 a = at(x, z) + Vec3{ in, 0, in }, b = at(x + 1, z) + Vec3{ -in, 0, in }, c = at(x + 1, z + 1) + Vec3{ -in, 0, -in }, d = at(x, z + 1) + Vec3{ in, 0, -in };
                m_overlay.line(a, b, color); m_overlay.line(b, c, color); m_overlay.line(c, d, color); m_overlay.line(d, a, color);
            }
    }

    void EditorApp::drawStreamStats()
    {
        m_ui.heading("Levels in Pieces");
        const game::StreamStats& s = m_game->stream().stats();
        if (!m_playing || s.parts == 0) { m_ui.textWrapped("Create > Levels: World Cells for a large world, Level Part for a level inside of this one. In Play mode the pieces near the player are loaded."); return; }
        m_ui.textf("Pieces           {} of {} here, {} on their way", s.here, s.parts, s.reading);
        m_ui.textf("Topmost entities {} and {} pictures", s.entities, s.pictures);
        m_ui.textf("Came / went      {} / {} ({} at once)", s.arrived, s.left, s.atOnce);
        m_ui.textf("Main thread      {:.2f} ms, most {:.2f} ms", s.ms, s.mostMs);
    }

    // ---- demo: --world-demo [cells along a side]. A town of cells with things that move and towers that are a level of their own.
    void EditorApp::createWorldDemoScene(u32 side)
    {
        m_scene.clear();
        m_selected = ecs::kNullEntity;
        ecs::Registry& reg = m_scene.registry();
        const auto material = [&](const char* name) { return m_assets->resolve(std::string("builtin://material/") + name, reflect::AssetKind::Material); };
        const u64 stone = material("Rough Stone"), wood = material("Wood");
        const auto paint = [&](EntityId e, u64 with) { if (with) reg.get<MeshRendererComponent>(e).material.id = with; };

        // The tower: a level that exists only here.
        {
            const EntityId tower = createBlock("Tower", BlockShape::Box, { 6, 14, 6 });
            paint(tower, stone);
            const EntityId roof = createBlock("Roof", BlockShape::Roof, { 7, 3, 7 }, tower);
            m_scene.transform(roof).position = { 0, 14, 0 };
            paint(roof, wood);
            const EntityId lamp = createLight(LightType::Point);
            m_scene.transform(lamp).position = { 0, 4, 4.5 };
            const EntityId crate = createPrimitive("Crate in the Tower Yard", m_assets->cube, wood, ecs::kNullEntity);
            m_scene.transform(crate).position = { 5, 0.5, 0 };
            reg.emplace<ColliderComponent>(crate);
            reg.emplace<RigidBodyComponent>(crate);
            m_scene.updateTransforms();
            LevelFile& f = m_levelFiles["demo://Tower"];
            f.made     = true;
            f.document = std::make_shared<const JsonValue>(JsonValue(cutLevel(m_scene, *m_assets, CutFor::Part).document));
            m_scene.clear();
        }

        reg.emplace<EnvironmentComponent>(m_scene.createEntity("Environment"));
        const EntityId sun = createLight(LightType::Directional);
        m_scene.transform(sun).rotation = Quat::fromEulerDegrees({ 42.0f, -50.0f, 0.0f });
        constexpr f32 kCell = 48.0f;
        const f64 half = side * kCell * 0.5;
        WorldCellsComponent& cells = reg.emplace<WorldCellsComponent>(m_scene.createEntity("World Cells"));
        cells.cellSize = kCell;
        cells.distance = 80.0f;
        const EntityId floor = createPrimitive("Floor", m_assets->cube, 0, ecs::kNullEntity);
        m_scene.transform(floor).position = { 0, -0.5, 0 };
        m_scene.transform(floor).scale = { static_cast<f32>(half * 2.0) + 200.0f, 1.0f, static_cast<f32>(half * 2.0) + 200.0f };
        reg.emplace<ColliderComponent>(floor);

        const u64 door = m_assets->resolve("Content/Classes/Library/Door.achclass", reflect::AssetKind::Class);
        for (u32 z = 0; z < side; ++z)
            for (u32 x = 0; x < side; ++x)
            {
                const DVec3 at{ -half + (x + 0.5) * kCell, 0, -half + (z + 0.5) * kCell };
                const u32 dice = (x * 7919u + z * 104729u + x * z * 31u) % 97u;
                if (dice % 11 == 0)
                {
                    const EntityId part = createLevelPart("demo://Tower");
                    m_scene.transform(part).position = at + DVec3{ -12, 0, 12 };
                    m_scene.transform(part).rotation = Quat::fromEulerDegrees({ 0, static_cast<f32>(dice) * 13.0f, 0 });
                }
                const f32 h = 3.0f + static_cast<f32>(dice % 5);
                const EntityId house = createBlock(std::format("House {} {}", x, z), BlockShape::Box, { 8, h, 6 });
                m_scene.transform(house).position = at + DVec3{ 8, 0, 8 };
                m_scene.transform(house).rotation = Quat::fromEulerDegrees({ 0, static_cast<f32>(dice % 4) * 90.0f, 0 });
                const EntityId roof = createBlock("Roof", BlockShape::Roof, { 9, 2.5f, 7 }, house);
                m_scene.transform(roof).position = { 0, h, 0 };
                paint(roof, wood);
                for (u32 i = 0; i < 6; ++i)
                {
                    const EntityId crate = createPrimitive("Crate", m_assets->cube, wood, ecs::kNullEntity);
                    m_scene.transform(crate).position = at + DVec3{ -6.0 + (i % 3) * 1.1, 0.5 + (i / 3) * 1.0, 3.0 };
                    reg.emplace<ColliderComponent>(crate);
                    reg.emplace<RigidBodyComponent>(crate);
                }
                for (u32 i = 0; i < 5; ++i)
                {
                    const EntityId post = createPrimitive("Post", m_assets->cylinder, stone, ecs::kNullEntity);
                    m_scene.transform(post).position = at + DVec3{ -20.0 + i * 9.0, 0.6, -20.0 };
                    m_scene.transform(post).scale = { 0.3f, 1.2f, 0.3f };
                    reg.emplace<ColliderComponent>(post);
                }
                const EntityId lamp = createLight(LightType::Point);
                m_scene.transform(lamp).position = at + DVec3{ 0, 3.5, -6 };
                if (door) m_scene.transform(m_assets->classLibrary().spawn(m_scene, door, {})).position = at + DVec3{ 4, 0, -8 };
            }

        // It drives round and round; the camera comes along.
        const f64 r = (std::max)(half * 0.7, 30.0);
        std::vector<Vec3> way;
        for (u32 i = 0; i < 16; ++i)
        {
            const f64 a = i * 2.0 * 3.14159265358979 / 16.0;
            way.push_back(DVec3{ std::cos(a) * r, 0.05, std::sin(a) * r }.toFloat());
        }
        const EntityId road = createCurve(CurveKind::Empty, ecs::kNullEntity, way);
        reg.get<SplineComponent>(road).closed = true;
        const EntityId cart = createPrimitive("Cart", m_assets->cube, wood, ecs::kNullEntity);
        m_scene.transform(cart).position = DVec3(way[0]);
        SplineFollowerComponent& f = reg.emplace<SplineFollowerComponent>(cart);
        f.spline.uuid = m_scene.uuid(road);
        f.speed  = 30.0f;
        f.offset = { 0, 0.6f, 0 };
        reg.emplace<StreamingSourceComponent>(cart);
        const EntityId eye = m_scene.createEntity("Camera", cart);
        CameraComponent& lens = reg.emplace<CameraComponent>(eye);
        lens.primary  = true;
        lens.priority = 10;  // it takes the view
        FollowCameraComponent& follow = reg.emplace<FollowCameraComponent>(eye);
        follow.distance = 14.0f;
        follow.height   = 3.0f;
        follow.collide  = false;
        m_scene.updateTransforms();
        EditorCamera& c = m_viewports[0].camera;
        c.position = DVec3(way[0]) + DVec3{ 10, 9, -30 };
        c.yaw   = -0.3f;
        c.pitch = -0.2f;
        for (ViewportPane& vp : m_viewports) vp.cameraCut = true;
        notify(std::format("A world of {} x {} cells", side, side));
    }

    // Previews, a level made of the selection, and what a scene with parts writes to its file.
    std::string EditorApp::checkLevelTools()
    {
        const Snapshot before = takeSnapshot("check");
        struct Back { EditorApp& a; const Snapshot& s; ~Back() { a.m_levelFiles.clear(); a.restoreSnapshot(s); a.m_undo.clear(); a.m_redo.clear(); a.m_clean = a.takeSnapshot(""); a.m_transactionOpen = false; a.m_dirty = false; } } back{ *this, before };
        std::error_code ec;
        const std::filesystem::path file = std::filesystem::temp_directory_path(ec) / std::format("AcheronLevelCheck{}.achscene", m_editorFrame);
        struct Tidy { const std::filesystem::path& f; ~Tidy() { std::error_code e; std::filesystem::remove(f, e); } } tidy{ file };
        m_scene.clear();
        m_selected = ecs::kNullEntity;
        m_also.clear();
        const EntityId wall = createBlock("Wall", BlockShape::Box, { 4, 3, 1 }), lamp = createLight(LightType::Point);
        m_scene.transform(wall).position = { 100, 5, 20 };
        m_scene.transform(lamp).position = { 101, 6, 20 };
        m_scene.updateTransforms();
        select(wall);
        selectMore({ lamp });
        const u64 wallId = m_scene.uuid(wall);
        if (!levelOfSelection(file.generic_string())) return "a level of the selection";
        const EntityId part = m_selected;
        if (m_scene.entityCount() != 1 || !m_scene.registry().has<LevelPartComponent>(part)) return "the selection is still there";
        updateLevelPreviews();
        const EntityId shown = m_scene.findByUuid(uuidInPart(wallId, m_scene.uuid(part)));
        if (!m_scene.isValid(shown) || m_scene.parentOf(shown) != part) return "the part does not show its level";
        if (const DVec3 at = m_scene.transform(shown).worldPosition; (at - DVec3{ 100, 5, 20 }).length() > 0.01) return std::format("the wall is at {:.2f} {:.2f} {:.2f}", at.x, at.y, at.z);
        if (pickable(shown) != part) return "a click on something of the part";
        const JsonValue saved(m_scene.serializeDocument(&m_assets->resolver()));
        if (saved["entities"].size() != 1 || saved["entities"][0]["children"].size() != 0) return "the scene saves what belongs to another level";
        const EntityId twin = m_scene.duplicate(part, &m_assets->resolver());
        m_scene.transform(twin).position = { 0, 0, 0 };
        m_scene.updateTransforms();
        updateLevelPreviews();
        if (m_scene.childrenOf(twin).size() != 2 || m_scene.childrenOf(part).size() != 2) return "two parts of the same level";
        if (levelsInside(m_scene).size() != 1) return "the levels a package needs";
        dropLevelPreviews();
        return m_scene.entityCount() == 2 ? std::string() : std::string("previews stay behind");
    }
}
