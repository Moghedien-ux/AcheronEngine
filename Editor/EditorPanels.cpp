// Acheron Studio — dockable panels: menu bar, toolbar, outliner, inspector (reflection
// driven), render settings, content browser, console, profiler, viewport and status bar.
#include "EditorApp.h"
#include <Acheron/Story/Story.h>
#include <Acheron/Render/QualityPresets.h>
#include <Acheron/Content/AssetCooker.h>
#include <Acheron/Content/GamePackager.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/World/LightPattern.h>
#include <Acheron/World/Foliage.h>
#include <Acheron/World/CreatureGenerator.h>
#include <Acheron/Anim/AnimRuntime.h>
#include <Acheron/Anim/BodyPlacement.h>
#include <Acheron/Anim/MotionMatch.h>
#include <Acheron/Anim/Face.h>
#include <Acheron/Anim/DynamicBones.h>
#include <Acheron/World/Cloth.h>
#include <Acheron/World/Morph.h>
#include <Acheron/World/TreeGenerator.h>
#include <Acheron/World/Terrain.h>
#include <Acheron/World/LargeTerrain.h>
#include <Acheron/World/TerrainGenerator.h>
#include <Acheron/Content/TerrainTiles.h>
#include <Acheron/UI/Interface.h>
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>

namespace acheron::editor
{
    using namespace world;
    using ui::Rect;
    using ui::rgba;

    namespace
    {
        const wchar_t* kSceneFilter = L"Acheron scene (*.achscene)\0*.achscene\0All files\0*.*\0";
        const wchar_t* kGltfFilter  = L"glTF 2.0 (*.gltf;*.glb)\0*.gltf;*.glb\0All files\0*.*\0";

        bool containsNoCase(std::string_view hay, std::string_view needle)
        {
            if (needle.empty()) return true;
            auto it = std::search(hay.begin(), hay.end(), needle.begin(), needle.end(),
                [](char a, char b) { return std::tolower(static_cast<u8>(a)) == std::tolower(static_cast<u8>(b)); });
            return it != hay.end();
        }

        u32 toDisplay(const Vec3& linear)
        {
            auto enc = [](f32 c) { return static_cast<u32>(std::clamp(std::pow(std::clamp(c, 0.0f, 1.0f), 1.0f / 2.2f), 0.0f, 1.0f) * 255.0f + 0.5f); };
            return rgba(enc(linear.x), enc(linear.y), enc(linear.z));
        }

        u32 nodeId(u64 uuid) { return static_cast<u32>(uuid ^ (uuid >> 32)) | 1u; }

        std::string formatBytes(u64 b)
        {
            if (b >= (1ull << 30)) return std::format("{:.2f} GiB", b / f64(1ull << 30));
            if (b >= (1ull << 20)) return std::format("{:.1f} MiB", b / f64(1ull << 20));
            return std::format("{:.1f} KiB", b / 1024.0);
        }
    }

    // =================================================================================
    // Menu bar & toolbar
    // =================================================================================
    void EditorApp::drawMenuBar(const Rect& r)
    {
        m_ui.beginMenuBar(r);
        if (m_stage && m_ui.beginMenu("File"))  // T21.2: the scene is put aside
        {
            if (m_ui.menuItem("Save Class", "Ctrl+S")) (void)saveClass();
            if (m_ui.menuItem("Back to the Scene")) m_closeClassNext = 1;
            if (m_ui.menuItem("Back without Saving")) m_closeClassNext = 2;
            m_ui.endMenu();
        }
        else if (!m_stage && m_ui.beginMenu("File"))
        {
            if (m_ui.menuItem("New Project...")) m_newProject.open = true;  // T25.10
            if (m_ui.menuItem("Open Project...")) askForProject();
            m_ui.separator();
            if (m_ui.menuItem("New Scene", "Ctrl+N")) newScene();
            if (m_ui.menuItem("Open Scene...", "Ctrl+O"))
            {
                if (auto p = m_window->openFileDialog(kSceneFilter)) loadScene(*p);
            }
            if (m_ui.menuItem("Save Scene", "Ctrl+S"))
            {
                if (m_scenePath.empty())
                {
                    if (auto p = m_window->saveFileDialog(kSceneFilter, L"achscene")) saveScene(*p);
                }
                else saveScene(m_scenePath);
            }
            if (m_ui.menuItem("Save Scene As...", "Ctrl+Shift+S"))
            {
                if (auto p = m_window->saveFileDialog(kSceneFilter, L"achscene")) saveScene(*p);
            }
            m_ui.separator();
            if (m_ui.menuItem("Import Sound..."))  // T25.6
                if (auto p = m_window->openFileDialog(L"Sound\0*.wav;*.mp3;*.flac;*.m4a;*.wma;*.aac\0All files\0*.*\0"))
                    if (const std::string path = importSoundFile(*p); !path.empty()) notify(std::format("Imported {}", path));
            if (m_ui.menuItem("Import glTF 2.0..."))
            {
                if (auto p = m_window->openFileDialog(kGltfFilter)) importGltf(*p);
            }
            if (m_ui.menuItem("Load Demo Scene")) { beginEdit("Demo Scene"); createDefaultScene(); }
            if (m_ui.menuItem("Load Phase 3 Showcase")) { beginEdit("Phase 3 Showcase"); createPhase3DemoScene(); }
            if (m_ui.menuItem("Load Smoke & Fire Demo")) { beginEdit("Smoke & Fire Demo"); createSmokeDemoScene(); }
            if (m_ui.menuItem("Load Physics Demo")) { beginEdit("Physics Demo"); createPhysicsDemoScene(200); }
            if (m_ui.menuItem("Load Vehicle Demo")) { beginEdit("Vehicle Demo"); createVehicleDemoScene(0); }
            if (m_ui.menuItem("Load Sounds Demo")) { beginEdit("Sounds Demo"); createSoundsDemoScene(); }
            if (m_ui.menuItem("Load Effects Demo")) { beginEdit("Effects Demo"); createEffectsDemoScene(1, false); }
            if (m_ui.menuItem("Load Large World Demo")) { beginEdit("Large World Demo"); createWorldDemoScene(24); }
            if (m_ui.menuItem("Load Building Demo")) { beginEdit("Building Demo"); createBuildingDemoScene(0); }
            if (m_ui.menuItem("Load Magic Attack Demo")) { beginEdit("Magic Attack Demo"); createMagicDemoScene(); }
            if (m_ui.menuItem("Load Combat VFX Demo")) { beginEdit("Combat VFX Demo"); createCombatDemoScene(); }
            m_ui.separator();
            if (m_ui.menuItem("Cook Assets to .achpak..."))
            {
                if (auto p = m_window->saveFileDialog(L"Acheron Pak (*.achpak)\0*.achpak\0All files\0*.*\0", L"achpak"))
                {
                    content::CookStats st{};
                    std::string err;
                    content::CookOptions co{};
                    co.clusterHierarchies = m_renderSettings.cookClusterHierarchies;
                    co.clusterStreaming = m_renderSettings.cookClusterStreaming;
                    co.pakTextures = m_renderSettings.cookPakTextures;
                    co.compress = m_renderSettings.cookCompress;
                    if (content::PakWriter::cookProject(m_scene, *m_assets, *p, st, err, co))
                        notify(std::format("Cooked {} ({:.1f} MiB, {} meshes)", *p, st.totalPakBytes / 1048576.0, st.meshes));
                    else notify(std::format("Cook failed: {}", err));
                }
            }
            if (m_ui.menuItem("Package Standalone Game..."))
            {
                if (auto p = m_window->saveFileDialog(L"Packaged Game Folder\0*.*\0", L""))
                {
                    std::string name = std::filesystem::path(*p).filename().string();
                    const auto res = packageGame(*p, name.empty() ? "AcheronGame" : name);
                    if (res.ok) notify(std::format("Packaged game -> {} ({:.1f} MiB)", res.executablePath, res.totalBytes / 1048576.0));
                    else notify(std::format("Package failed: {}", res.error));
                }
            }
            if (m_ui.menuItem("Take the Map of This Level")) takeMap(ecs::kNullEntity);  // T26.15
            m_ui.tooltip("A picture from above for the Map widget. Without a World Map entity one is made that covers the whole level.");
            if (m_ui.menuItem("Make a Patch for a Packaged Game...")) makePart({});  // T26.14
            m_ui.tooltip("Compares the project with a game that was given out and writes only what is different.");
            m_ui.separator();
            if (m_ui.menuItem("Exit", "Alt+F4")) m_quit = true;
            m_ui.endMenu();
        }
        if (m_ui.beginMenu("Edit"))
        {
            const std::string undoLabel = m_undo.empty() ? std::string("Undo") : std::format("Undo {}", m_undo.back().label);
            const std::string redoLabel = m_redo.empty() ? std::string("Redo") : std::format("Redo {}", m_redo.back().label);
            if (m_ui.menuItem(undoLabel + "##undo", "Ctrl+Z", false, !m_undo.empty() && !m_playing)) undo();
            if (m_ui.menuItem(redoLabel + "##redo", "Ctrl+Y", false, !m_redo.empty() && !m_playing)) redo();
            m_ui.separator();
            const bool sel = m_scene.isValid(m_selected);
            if (m_ui.menuItem("Duplicate", "Ctrl+D", false, sel)) duplicateSelection();
            if (m_ui.menuItem("Delete", "Del", false, sel)) deleteSelection();
            if (m_ui.menuItem("Focus Selection", "F", false, sel)) focusSelection();
            m_ui.separator();
            if (m_ui.menuItem("Translate", "W", m_gizmoMode == GizmoMode::Translate)) m_gizmoMode = GizmoMode::Translate;
            if (m_ui.menuItem("Rotate", "E", m_gizmoMode == GizmoMode::Rotate)) m_gizmoMode = GizmoMode::Rotate;
            if (m_ui.menuItem("Scale", "R", m_gizmoMode == GizmoMode::Scale)) m_gizmoMode = GizmoMode::Scale;
            if (m_ui.menuItem("Local Space", {}, m_gizmoLocal)) m_gizmoLocal = !m_gizmoLocal;
            if (m_ui.menuItem("Snapping", "hold Ctrl", m_snap)) m_snap = !m_snap;
            m_ui.endMenu();
        }
        if (m_ui.beginMenu("Create"))
        {
            drawCreateMenuItems(ecs::kNullEntity);
            m_ui.endMenu();
        }
        if (m_ui.beginMenu("View"))
        {
            if (m_ui.menuItem("Grid", "G", m_renderSettings.grid)) m_renderSettings.grid = !m_renderSettings.grid;
            if (m_ui.menuItem("Selection Outline", {}, m_renderSettings.selectionOutline)) m_renderSettings.selectionOutline = !m_renderSettings.selectionOutline;
            if (m_ui.menuItem("Shadows", {}, m_renderSettings.shadows)) m_renderSettings.shadows = !m_renderSettings.shadows;
            if (m_ui.menuItem("Light & Camera Icons", {}, m_showIcons)) m_showIcons = !m_showIcons;
            if (m_ui.menuItem("Temporal AA", {}, m_renderSettings.taa)) m_renderSettings.taa = !m_renderSettings.taa;
            m_ui.separator();
            if (m_ui.menuItem("Single Viewport", {}, m_viewportLayout == ViewportLayout::Single)) { m_viewportLayout = ViewportLayout::Single; m_activeViewport = 0; }
            if (m_ui.menuItem("Split Viewports (2-Pane)", {}, m_viewportLayout == ViewportLayout::Split2)) m_viewportLayout = ViewportLayout::Split2;
            if (m_ui.menuItem("Quad Viewports (4-Pane)", {}, m_viewportLayout == ViewportLayout::Quad4)) m_viewportLayout = ViewportLayout::Quad4;
            m_ui.separator();
            for (u32 i = 0; i < static_cast<u32>(render::DebugView::Count); ++i)
            {
                const auto v = static_cast<render::DebugView>(i);
                if (m_ui.menuItem(render::debugViewName(v), {}, m_renderSettings.debugView == v)) m_renderSettings.debugView = v;
            }
            m_ui.endMenu();
        }
        if (m_ui.beginMenu("Play"))
        {
            if (m_ui.menuItem(m_playing ? "Stop" : "Play", m_playing ? "Esc" : "Ctrl+P")) { if (m_playing) stop(); else play(); }
            if (m_ui.menuItem("Pause", {}, m_paused, m_playing)) m_paused = !m_paused;
            m_ui.endMenu();
        }
        if (m_ui.beginMenu("Help"))
        {
            m_ui.textDim("Viewport: RMB + WASD/QE fly, wheel speed");
            m_ui.textDim("MMB pan, Alt+LMB orbit, F focus");
            m_ui.textDim("W/E/R gizmo modes, Ctrl = snap");
            m_ui.textDim("Drag assets from Content into the viewport");
            m_ui.endMenu();
        }
        m_ui.endMenuBar();

        const std::string info = std::format("{}  |  {:.0f} FPS", m_device->caps().adapterName, m_fpsSmoothed);
        const f32 tw = m_ui.textWidth(info);
        m_ui.drawText(m_ui.draw(), { r.right() - tw - m_ui.style().padding, r.y + (r.h - m_font.lineHeight()) * 0.5f }, info, m_ui.style().textDim);
    }

    void EditorApp::drawCreateMenuItems(EntityId parent)
    {
        const bool child = m_scene.isValid(parent);
        auto place = [&](EntityId e) {
            if (!child) placeNew(e);  // T25.3: onto what is in the middle of the view
            m_scene.updateTransforms();
            select(e);
        };
        if (m_ui.menuItem("Empty Entity")) { beginEdit("Create"); place(m_scene.createEntity("Entity", parent)); }
        if (m_ui.beginSubMenu("Shapes"))
        {
            struct Item { const char* name; u64 mesh; };
            const Item meshes[] = { { "Cube", m_assets->cube }, { "Sphere", m_assets->sphere }, { "Plane", m_assets->plane },
                                    { "Cylinder", m_assets->cylinder }, { "Cone", m_assets->cone }, { "Torus", m_assets->torus } };
            for (const Item& it : meshes)
            {
                if (m_ui.menuItem(it.name)) { beginEdit("Create"); place(createPrimitive(it.name, it.mesh, 0, parent)); }
            }
            m_ui.endSubMenu();
        }
        drawBuildMenus(parent);  // T25.3
        drawLevelMenus(parent);  // T25.4
        if (m_ui.beginSubMenu("Lights and Cameras"))
        {
            if (m_ui.menuItem("Directional Light")) { beginEdit("Create"); place(createLight(LightType::Directional, parent)); }
            if (m_ui.menuItem("Point Light")) { beginEdit("Create"); place(createLight(LightType::Point, parent)); }
            if (m_ui.menuItem("Spot Light")) { beginEdit("Create"); place(createLight(LightType::Spot, parent)); }
            if (m_ui.menuItem("Rectangle Light")) { beginEdit("Create"); place(createLight(LightType::Rect, parent)); }
            if (m_ui.menuItem("Disk Light")) { beginEdit("Create"); place(createLight(LightType::Disk, parent)); }
            if (m_ui.menuItem("Camera"))
            {
                beginEdit("Create");
                const EntityId e = m_scene.createEntity("Camera", parent);
                m_scene.registry().emplace<CameraComponent>(e).primary = false;
                place(e);
            }
            if (m_ui.menuItem("Screen"))  // T26.9
            {
                beginEdit("Create");
                const EntityId e = m_scene.createEntity("Screen", parent);
                m_scene.registry().emplace<MeshRendererComponent>(e).mesh = AssetRef{ m_assets->resolve("builtin://mesh/cube", reflect::AssetKind::Mesh) };
                m_scene.registry().emplace<ScreenComponent>(e);
                place(e);
                m_scene.transform(e).scale = { 1.6f, 0.9f, 0.04f };
            }
            m_ui.endSubMenu();
        }
        if (m_ui.beginSubMenu("Characters"))
        {
            if (m_ui.menuItem("Skinned Character (Anim Graph + IK)"))
            {
                beginEdit("Create Skinned Character");
                const u64 meshId = content::AssetDatabase::idFromPath("builtin://mesh/mannequin");
                const u64 skelId = content::AssetDatabase::idFromPath("builtin://skeleton/mannequin");
                const u64 matId  = m_assets->resolve("builtin://material/Copper", reflect::AssetKind::Material);
                const EntityId e = createPrimitive("Animated Character", meshId, matId, parent);
                auto& sk = m_scene.registry().emplace<SkinnedMeshComponent>(e);
                sk.skeleton.id = skelId;
                sk.speedParam  = 0.5f;
                sk.showSkeleton = true;
                place(e);
            }
            if (m_ui.menuItem("Creature"))  // T13.1
            {
                beginEdit("Create Creature");
                const EntityId e = world::spawnCreature(m_scene, *m_assets, {}, 0.0f, false);
                if (parent != ecs::kNullEntity) m_scene.setParent(e, parent);
                place(e);
                m_scene.updateTransforms();
                select(e);
            }
            if (m_ui.menuItem("Creature with Cape"))  // T13.5
            {
                beginEdit("Create Creature with Cape");
                const EntityId e = world::spawnCreature(m_scene, *m_assets, {}, 0.0f, false, true);
                if (parent != ecs::kNullEntity) m_scene.setParent(e, parent);
                place(e);
                m_scene.updateTransforms();
                select(e);
            }
            if (m_ui.menuItem("Player"))  // T16.2, T21.5
            {
                beginEdit("Create Player");
                const EntityId e = spawnPlayer({}, 0.0f, true);
                if (parent != ecs::kNullEntity) m_scene.setParent(e, parent);
                place(e);
                m_scene.updateTransforms();
                select(e);
            }
            if (m_ui.menuItem("Playable Character (Controller + Anim)"))
            {
                beginEdit("Create Playable Character");
                const u64 meshId = content::AssetDatabase::idFromPath("builtin://mesh/mannequin");
                const u64 skelId = content::AssetDatabase::idFromPath("builtin://skeleton/mannequin");
                const EntityId e = createPrimitive("Player Character", meshId, m_assets->resolve("builtin://material/Blue Plastic", reflect::AssetKind::Material), parent);
                auto& sk = m_scene.registry().emplace<SkinnedMeshComponent>(e);
                sk.skeleton.id = skelId;
                auto& cc = m_scene.registry().emplace<CharacterControllerComponent>(e);
                cc.enablePlayerInput = true;
                place(e);
            }
            m_ui.endSubMenu();
        }
        if (m_ui.beginSubMenu("2D"))  // T25.7
        {
            const DVec3 at = m_viewports[0].camera.position + DVec3(m_viewports[0].camera.forward() * 6.0f);
            u32 n = 0;
            for (const u64 id : std::vector<u64>(m_assets->sprites()))
            {
                if (m_assets->pathOf(id).contains("://")) continue;
                ++n;
                if (m_ui.menuItem(std::format("Sprite: {}", m_assets->nameOf(id)))) place(placeSprite(id, at, false));
                if (m_ui.menuItem(std::format("Tile Map: {}", m_assets->nameOf(id)))) { place(placeSprite(id, at, true)); openSprite(id); }
            }
            if (m_ui.menuItem("New Sheet From an Image..."))
                if (const auto p = m_window->openFileDialog(L"Image\0*.png;*.tga;*.bmp;*.jpg;*.jpeg\0All files\0*.*\0")) createSprite(*p);
            if (!n) m_ui.textDim("No sheets in Content/Sprites yet");
            m_ui.endSubMenu();
        }
        if (m_ui.beginSubMenu("Vehicles"))
        {
            for (const char* kind : { "Car", "Boat", "Glider" })  // T25.2: classes of the library
                if (m_ui.menuItem(std::format("{} (Vehicle Class)", kind).c_str()))
                {
                    beginEdit("Create Vehicle");
                    const u64 id = m_assets->resolve(std::format("Content/Classes/Library/{}.achclass", kind), reflect::AssetKind::Class);
                    if (const EntityId e = m_assets->classLibrary().spawn(m_scene, id, {}); m_scene.isValid(e)) place(e);
                }
            m_ui.endSubMenu();
        }
        if (m_ui.beginSubMenu("Land and Water"))
        {
            if (m_ui.menuItem("Terrain (Heightfield + Sculpt)"))
            {
                beginEdit("Create Terrain");
                const EntityId e = m_scene.createEntity("Terrain", parent);
                m_scene.registry().emplace<TerrainComponent>(e);
                m_scene.updateTransforms();
                select(e);
            }
            if (m_ui.menuItem("Large Terrain (2-16 km, Streamed)"))
            {
                beginEdit("Create Large Terrain");
                const EntityId e = m_scene.createEntity("Large Terrain", parent);
                m_scene.registry().emplace<LargeTerrainComponent>(e).size = LargeTerrainSize::Km4;
                m_scene.updateTransforms();
                select(e);
            }
            if (m_ui.menuItem("River"))
            {
                beginEdit("Create River");
                const auto e = m_scene.createEntity("River", parent);
                place(e);
                m_scene.registry().emplace<RiverComponent>(e);
                for (int j=0; j<4; ++j)
                    m_scene.transform(m_scene.createEntity("Point",e)).position = {2.0*(j%2),-0.1*j,14.0*j};
                m_scene.updateTransforms();
                select(e);
            }
            if (m_ui.menuItem("Lake"))
            {
                beginEdit("Create Lake");
                const auto e = m_scene.createEntity("Lake", parent);
                place(e);
                m_scene.registry().emplace<LakeComponent>(e);
                m_scene.updateTransforms();
                select(e);
            }
            if (m_ui.menuItem("Road (Large Terrain)"))
            {
                beginEdit("Create Road");
                const EntityId e = m_scene.createEntity("Road", parent);
                place(e);
                m_scene.registry().emplace<RoadComponent>(e);
                for (i32 i = 0; i < 4; ++i)
                    m_scene.transform(m_scene.createEntity(std::format("Point {}", i + 1), e)).position = { i * 15.0 - 22.5, 0.0, (i % 2 ? 4.0 : -4.0) };
                m_scene.updateTransforms();
                select(e);
            }
            if (m_ui.menuItem("Streaming Source (World Partition)"))
            {
                beginEdit("Create Streaming Source");
                const EntityId e = m_scene.createEntity("Streaming Source", parent);
                m_scene.registry().emplace<StreamingSourceComponent>(e);
                place(e);
            }
            if (m_ui.menuItem("Ocean"))
            {
                beginEdit("Create");
                const EntityId e = m_scene.createEntity("Ocean", parent);
                m_scene.registry().emplace<OceanComponent>(e);
                place(e);
            }
            if (m_ui.menuItem("Environment"))
            {
                beginEdit("Create");
                const EntityId e = m_scene.createEntity("Environment", parent);
                m_scene.registry().emplace<EnvironmentComponent>(e);
                place(e);
            }
            m_ui.endSubMenu();
        }
        if (m_ui.beginSubMenu("Plants"))
        {
            if (m_ui.menuItem("Biome (Large Terrain)"))
            {
                beginEdit("Create Biome");
                const EntityId e = createBiome(parent);
                m_scene.updateTransforms();
                select(e);
            }
            for (const auto& [label, mesh, material] : { std::array{ "Oak", "tree_oak", "Oak Tree" }, std::array{ "Birch", "tree_birch", "Birch Tree" }, std::array{ "Fir", "tree_fir", "Fir Tree" } })
                if (m_ui.menuItem(std::format("Tree: {}", label)))  // T11.5
                {
                    beginEdit("Create Tree");
                    const u64 id = content::AssetDatabase::idFromPath(std::format("builtin://mesh/{}", mesh)), mat = content::AssetDatabase::idFromPath(std::format("builtin://material/{}", material));
                    (void)world::loadBuiltinTree(*m_assets, id);
                    (void)world::loadBuiltinTree(*m_assets, mat);
                    const EntityId e = createPrimitive(label, id, mat, parent);
                    m_scene.updateTransforms();
                    select(e);
                }
            if (m_ui.menuItem("Grass (Large Terrain)"))
            {
                beginEdit("Create Grass");
                const EntityId e = createGrass(parent);
                m_scene.updateTransforms();
                select(e);
            }
            if (m_ui.menuItem("Biome Clearing"))
            {
                beginEdit("Create Biome Clearing");
                const EntityId e = m_scene.createEntity("Clearing", parent);
                place(e);
                m_scene.registry().emplace<BiomeClearingComponent>(e);
                m_scene.updateTransforms();
                select(e);
            }
            if (m_ui.menuItem("Foliage Meadow (Grass)"))
            {
                beginEdit("Create Grass Foliage");
                const EntityId e = m_scene.createEntity("Grass Meadow", parent);
                auto& fc = m_scene.registry().emplace<FoliageComponent>(e);
                fc.mesh.id       = content::AssetDatabase::idFromPath("builtin://mesh/grass_clump");
                fc.material.id   = content::AssetDatabase::idFromPath("builtin://material/Grass Foliage");
                fc.instanceCount = 600;
                fc.scatterRadius = 35.0f;
                fc.windStrength  = 0.8f;
                m_scene.updateTransforms();
                select(e);
            }
            if (m_ui.menuItem("Foliage Forest (Pines)"))
            {
                beginEdit("Create Pine Forest");
                const EntityId e = m_scene.createEntity("Pine Forest", parent);
                auto& fc = m_scene.registry().emplace<FoliageComponent>(e);
                fc.mesh.id       = content::AssetDatabase::idFromPath("builtin://mesh/pine_tree");
                fc.material.id   = content::AssetDatabase::idFromPath("builtin://material/Pine Foliage");
                fc.instanceCount = 120;
                fc.scatterRadius = 48.0f;
                fc.minScale      = 0.85f;
                fc.maxScale      = 1.65f;
                fc.windStrength  = 0.35f;
                fc.impostor      = true;
                m_scene.updateTransforms();
                select(e);
            }
            m_ui.endSubMenu();
        }
        if (m_ui.beginSubMenu("Physics"))
        {
            if (m_ui.menuItem("Physics Crate (Rigid Body)"))
            {
                beginEdit("Create Physics Crate");
                const EntityId e = createPrimitive("Physics Crate", m_assets->cube, m_assets->resolve("builtin://material/Copper", reflect::AssetKind::Material), parent);
                auto& rb = m_scene.registry().emplace<RigidBodyComponent>(e);
                rb.mass = 2.5f;
                auto& col = m_scene.registry().emplace<ColliderComponent>(e);
                col.shape = ColliderShape::Box;
                col.halfExtents = { 0.5f, 0.5f, 0.5f };
                place(e);
                m_scene.transform(e).position.y += 2.0;
                m_scene.updateTransforms();
            }
            if (m_ui.menuItem("Physics Sphere (Bouncy)"))
            {
                beginEdit("Create Physics Sphere");
                const EntityId e = createPrimitive("Physics Sphere", m_assets->sphere, m_assets->resolve("builtin://material/Gold", reflect::AssetKind::Material), parent);
                auto& rb = m_scene.registry().emplace<RigidBodyComponent>(e);
                rb.mass = 1.5f;
                rb.restitution = 0.65f;
                auto& col = m_scene.registry().emplace<ColliderComponent>(e);
                col.shape = ColliderShape::Sphere;
                col.radius = 0.5f;
                place(e);
                m_scene.transform(e).position.y = (std::max)(m_scene.transform(e).position.y, 5.0);
                m_scene.updateTransforms();
            }
            if (m_ui.menuItem("Breakable Crate"))  // T25.9
            {
                beginEdit("Create Breakable Crate");
                const EntityId e = createPrimitive("Breakable Crate", m_assets->cube, m_assets->resolve("builtin://material/Wood", reflect::AssetKind::Material), parent);
                m_scene.registry().emplace<RigidBodyComponent>(e).mass = 25.0f;
                m_scene.registry().emplace<ColliderComponent>(e).material = "Wood";
                BreakableComponent& b = m_scene.registry().emplace<BreakableComponent>(e);
                b.pattern   = BreakPattern::Splinters;
                b.effect.id = m_assets->resolve("Content/Classes/Library/BreakDust.achclass", reflect::AssetKind::Class);
                b.sound.id  = m_assets->resolve("builtin://audio/impact", reflect::AssetKind::Audio);
                place(e);
                m_scene.transform(e).position.y += 0.5;
                m_scene.updateTransforms();
            }
            if (m_ui.menuItem("Breakable Wall"))
            {
                beginEdit("Create Breakable Wall");
                const EntityId e = createPrimitive("Breakable Wall", m_assets->cube, m_assets->defaultMaterial, parent);
                m_scene.transform(e).scale = { 4.0f, 3.0f, 0.3f };
                m_scene.registry().emplace<ColliderComponent>(e).material = "Stone";
                BreakableComponent& b = m_scene.registry().emplace<BreakableComponent>(e);
                b.pattern   = BreakPattern::Bricks;
                b.inside.id = m_assets->resolve("builtin://material/Rough Stone", reflect::AssetKind::Material);
                b.pieces    = 80;
                b.strength  = 40.0f;
                b.effect.id = m_assets->resolve("Content/Classes/Library/BreakDust.achclass", reflect::AssetKind::Class);
                b.sound.id  = m_assets->resolve("builtin://audio/impact", reflect::AssetKind::Audio);
                place(e);
                m_scene.transform(e).position.y += 1.5;
                m_scene.updateTransforms();
            }
            // T25.1
            if (m_ui.menuItem("Physics Door (Hinge)"))
            {
                beginEdit("Create Physics Door");
                const EntityId e = createPrimitive("Physics Door", m_assets->cube, m_assets->resolve("builtin://material/Copper", reflect::AssetKind::Material), parent);
                m_scene.transform(e).scale = { 1.0f, 2.1f, 0.06f };
                m_scene.registry().emplace<ColliderComponent>(e).material = "Wood";
                auto& rb = m_scene.registry().emplace<RigidBodyComponent>(e);
                rb.mass = 25.0f;
                rb.angularDamping = 0.6f;
                auto& j = m_scene.registry().emplace<JointComponent>(e);
                j.anchor  = { -0.5f, 0.0f, 0.0f };
                j.limited = true;
                j.low     = -100.0f;
                j.high    = 100.0f;
                place(e);
                m_scene.transform(e).position.y += 1.1;
                m_scene.updateTransforms();
            }
            if (m_ui.menuItem("Hanging Chain (Ball Joints)"))
            {
                beginEdit("Create Hanging Chain");
                const u64 metal = m_assets->resolve("builtin://material/Copper", reflect::AssetKind::Material);
                const EntityId chain = m_scene.createEntity("Hanging Chain", parent);
                place(chain);
                m_scene.transform(chain).position.y += 3.0;
                EntityId above = ecs::kNullEntity;
                for (u32 i = 0; i < 8; ++i)
                {
                    const EntityId e = createPrimitive(std::format("Link {}", i + 1), m_assets->cube, metal, chain);
                    m_scene.transform(e).position = { 0.0, -0.15 - 0.3 * i, 0.0 };
                    m_scene.transform(e).scale = { 0.08f, 0.28f, 0.08f };
                    m_scene.registry().emplace<ColliderComponent>(e).material = "Metal";
                    m_scene.registry().emplace<RigidBodyComponent>(e).mass = 2.0f;
                    auto& j = m_scene.registry().emplace<JointComponent>(e);
                    j.kind   = JointKind::Ball;
                    j.anchor = { 0.0f, 0.15f / 0.28f, 0.0f };
                    if (m_scene.isValid(above)) j.other.uuid = m_scene.uuid(above);
                    above = e;
                }
                m_scene.updateTransforms();
                select(chain);
            }
            if (m_ui.menuItem("Force Zone (Wind)"))
            {
                beginEdit("Create Force Zone");
                const EntityId e = m_scene.createEntity("Force Zone", parent);
                auto& col = m_scene.registry().emplace<ColliderComponent>(e);
                col.isTrigger   = true;
                col.halfExtents = { 1.5f, 3.0f, 1.5f };
                m_scene.registry().emplace<ForceZoneComponent>(e);
                place(e);
            }
            m_ui.endSubMenu();
        }
        if (m_ui.beginSubMenu("Effects and Sound"))
        {
            if (m_ui.menuItem("Cloth Banner"))
            {
                beginEdit("Create Cloth Banner");
                const EntityId e = createClothBanner({}, 0.0f, world::kClothMaterial);
                if (parent != ecs::kNullEntity) m_scene.setParent(e, parent);
                place(e);
                m_scene.updateTransforms();
                select(e);
            }
            if (m_ui.beginSubMenu("Effect"))  // T25.5
            {
                for (const u64 id : std::vector<u64>(m_assets->effects()))
                    if (!m_assets->pathOf(id).contains("://") && m_ui.menuItem(m_assets->nameOf(id)))
                    {
                        beginEdit("Create Effect");
                        const EntityId e = m_scene.createEntity(m_assets->nameOf(id), parent);
                        m_scene.registry().emplace<EffectComponent>(e).effect.id = id;
                        place(e);
                    }
                m_ui.separator();
                if (m_ui.menuItem("New Effect...")) createEffect({});
                m_ui.endSubMenu();
            }
            if (m_ui.beginSubMenu("Weather"))  // T26.1
            {
                for (const u64 id : std::vector<u64>(m_assets->weathers()))
                    if (m_ui.menuItem(m_assets->nameOf(id))) useWeather(id);
                m_ui.separator();
                if (m_ui.menuItem("New Weather...")) createWeather(0);
                if (m_ui.menuItem("Weather Cycle"))
                {
                    beginEdit("Create Weather Cycle");
                    const EntityId e = m_scene.createEntity("Weather Cycle", parent);
                    auto& c = m_scene.registry().emplace<WeatherCycleComponent>(e);
                    for (const char* name : { "Clear", "Cloudy", "Rain" })
                        if (const u64 id = world::findWeather(*m_assets, name)) c.kinds.push_back({ id });
                    select(e);
                }
                m_ui.tooltip("One weather after the other while the game runs.");
                m_ui.endSubMenu();
            }
            if (m_ui.menuItem("GPU Particle Emitter"))
            {
                beginEdit("Create Particle Emitter");
                const EntityId e = m_scene.createEntity("Particle Emitter", parent);
                m_scene.registry().emplace<ParticleEmitterComponent>(e);
                place(e);
            }
            if (m_ui.beginSubMenu("Sound or Music"))  // T25.6
            {
                for (const u64 id : std::vector<u64>(m_assets->sounds()))
                    if (const std::string path = m_assets->pathOf(id); !path.contains("://") && !path.ends_with(audio::kMixExtension) && m_ui.menuItem(m_assets->nameOf(id)))
                    {
                        const EntityId e = placeSound(id, {});
                        if (parent != ecs::kNullEntity) m_scene.setParent(e, parent);
                        place(e);
                    }
                m_ui.separator();
                if (m_ui.menuItem("New Sound...")) createSound(false);
                if (m_ui.menuItem("New Music...")) createSound(true);
                m_ui.endSubMenu();
            }
            if (m_ui.menuItem("Sound Zone"))
            {
                beginEdit("Create Sound Zone");
                const EntityId e = m_scene.createEntity("Sound Zone", parent);
                m_scene.registry().emplace<SoundZoneComponent>(e);
                place(e);
            }
            m_ui.tooltip("A place with its own reverb, ambience, music or mixer snapshot.");
            if (m_ui.menuItem("Look Zone"))  // T26.2
            {
                beginEdit("Create Look Zone");
                const EntityId e = m_scene.createEntity("Look Zone", parent);
                m_scene.registry().emplace<LookZoneComponent>(e).changes = { "exposure + 0.5" };
                place(e);
            }
            m_ui.tooltip("A place, an hour or a moment of the story with its own light, fog, colors or weather.");
            if (m_ui.menuItem("World Map"))  // T26.15
            {
                beginEdit("Create World Map");
                const EntityId e = m_scene.createEntity("World Map", parent);
                m_scene.registry().emplace<WorldMapComponent>(e);
                place(e);
            }
            m_ui.tooltip("A picture of the level from above, and what of it the players know. Map widgets of interfaces show it.");
            if (m_ui.menuItem("Place To Use"))  // T26.5
            {
                beginEdit("Create Place To Use");
                const EntityId e = m_scene.createEntity("Place To Use", parent);
                m_scene.registry().emplace<UsePlaceComponent>(e);
                place(e);
            }
            m_ui.tooltip("Somewhere to sit, work or lean. Who takes it has it to itself.");
            if (m_ui.menuItem("Population"))
            {
                beginEdit("Create Population");
                const EntityId e = m_scene.createEntity("Population", parent);
                m_scene.registry().emplace<PopulationComponent>(e);
                place(e);
            }
            m_ui.tooltip("Entities of a class that appear around here, out of sight, when somebody comes near, and go again.");
            if (m_ui.menuItem("3D Spatial Audio Source"))
            {
                beginEdit("Create Audio Source");
                const EntityId e = m_scene.createEntity("Audio Source", parent);
                auto& a = m_scene.registry().emplace<AudioSourceComponent>(e);
                a.clip.id = m_builtinAudio.campfire;
                a.loop    = true;
                a.spatial3D = true;
                place(e);
            }
            m_ui.endSubMenu();
        }
        if (m_ui.beginSubMenu("Scripts and Prefabs"))
        {
            if (m_ui.menuItem("Class..."))  // T21.5
            {
                m_bottomTab     = 0;
                m_contentFilter = kClassFilter;
                notify("Drag a class from the content browser into the scene");
            }
            if (m_ui.menuItem("Scripted Orbiting Orb (AcheronScript)"))
            {
                beginEdit("Create Scripted Orb");
                const EntityId e = createPrimitive("Scripted Orb", m_assets->sphere, m_assets->resolve("builtin://material/Emissive Orange", reflect::AssetKind::Material), parent);
                auto& sc = m_scene.registry().emplace<ScriptComponent>(e);
                sc.script.id = m_builtinScripts.orbit;
                sc.paramA = 2.5f;
                sc.paramB = 1.6f;
                place(e);
                m_scene.transform(e).scale = { 0.7f, 0.7f, 0.7f };
                m_scene.updateTransforms();
            }
            if (m_ui.menuItem("Prefab: Torch Pillar"))
            {
                beginEdit("Instantiate Prefab");
                const DVec3 pos = child ? DVec3{ 0, 0, 0 } : (m_viewports[0].camera.position + m_viewports[0].camera.forward() * 6.0f);
                const EntityId e = world::instantiatePrefab(m_scene, *m_assets, m_builtinPrefabs.torchPillar, { pos.x, 1.5, pos.z }, parent);
                select(e);
            }
            if (m_ui.menuItem("Prefab: Physics Crate"))
            {
                beginEdit("Instantiate Prefab");
                const DVec3 pos = child ? DVec3{ 0, 2, 0 } : (m_viewports[0].camera.position + m_viewports[0].camera.forward() * 6.0f);
                const EntityId e = world::instantiatePrefab(m_scene, *m_assets, m_builtinPrefabs.physicsCrate, { pos.x, (std::max)(pos.y, 3.0), pos.z }, parent);
                select(e);
            }
            m_ui.endSubMenu();
        }
        if (!child && m_ui.beginSubMenu("Test Content"))
        {
            if (!child && m_ui.menuItem("Object Field (2500 objects)"))
            {
                beginEdit("Create");
                select(createObjectField(2500));
            }
            if (!child && m_ui.menuItem("Light Grid (256 point lights)"))
            {
                beginEdit("Create");
                select(createLightGrid(256));
            }
            if (!child && m_ui.menuItem("Texture Streaming Gallery (48 x 4K maps)"))
            {
                beginEdit("Create");
                select(createStreamingGallery());
            }
            m_ui.endSubMenu();
        }
    }

    void EditorApp::drawToolbar(const Rect& r)
    {
        const ui::Style& st = m_ui.style();
        m_ui.beginPanel("Toolbar", r, false, st.headerBg);
        if (m_ui.iconButton("##translate", ui::Icon::Translate, m_gizmoMode == GizmoMode::Translate, "Translate (W)")) m_gizmoMode = GizmoMode::Translate;
        m_ui.sameLine(2);
        if (m_ui.iconButton("##rotate", ui::Icon::Rotate, m_gizmoMode == GizmoMode::Rotate, "Rotate (E)")) m_gizmoMode = GizmoMode::Rotate;
        m_ui.sameLine(2);
        if (m_ui.iconButton("##scale", ui::Icon::Scale, m_gizmoMode == GizmoMode::Scale, "Scale (R)")) m_gizmoMode = GizmoMode::Scale;
        m_ui.sameLine(10);
        if (m_ui.button(m_gizmoLocal ? "Local##space" : "World##space", { 64 * st.scale, 0 })) m_gizmoLocal = !m_gizmoLocal;
        m_ui.tooltip("Gizmo space");
        m_ui.sameLine(2);
        if (m_ui.button(m_snap ? "Snap: On##snap" : "Snap: Off##snap", { 84 * st.scale, 0 })) m_snap = !m_snap;
        m_ui.tooltip("Move, turn and scale in steps (hold Ctrl to snap for a moment)");
        m_ui.sameLine(2);
        drawSnapMenu();  // T25.3
        m_ui.sameLine(10);
        const char* vpLabel = m_viewportLayout == ViewportLayout::Single ? "1x View##vpl"
                            : (m_viewportLayout == ViewportLayout::Split2 ? "2x Split##vpl" : "4x Quad##vpl");
        if (m_ui.button(vpLabel, { 82 * st.scale, 0 }))
        {
            m_viewportLayout = static_cast<ViewportLayout>((static_cast<u8>(m_viewportLayout) + 1) % 3);
            if (m_activeViewport >= viewportCount()) m_activeViewport = 0;
        }
        m_ui.tooltip("Cycle viewport layout: Single / 2-Pane Split / 4-Pane Quad");
        if (m_stage) drawStageBar();

        // Centered play controls
        const f32 btn = m_ui.frameHeight();
        const f32 centerX = r.x + r.w * 0.5f - (btn * 3 + 4) * 0.5f;
        m_ui.sameLine((std::max)(8.0f, centerX - m_ui.lastItem().rect.right()));
        if (m_ui.iconButton("##play", ui::Icon::Play, m_playing && !m_paused, m_playing ? "Playing" : "Play (Ctrl+P)"))
        {
            if (!m_playing) play();
            else m_paused = false;
        }
        m_ui.sameLine(2);
        if (m_ui.iconButton("##pause", ui::Icon::Pause, m_paused, "Pause") && m_playing) m_paused = !m_paused;
        m_ui.sameLine(2);
        if (m_ui.iconButton("##stop", ui::Icon::Stop, false, "Stop (Esc)")) stop();

        // Right side: view mode
        const f32 comboW = 190.0f * st.scale;
        const Rect right{ r.right() - comboW - st.padding * 2, r.y, comboW + st.padding * 2, r.h };
        m_ui.beginPanel("ViewMode", right, false, 0);
        static const std::vector<std::string> modes = [] {
            std::vector<std::string> v;
            for (u32 i = 0; i < static_cast<u32>(render::DebugView::Count); ++i) v.emplace_back(render::debugViewName(static_cast<render::DebugView>(i)));
            return v;
        }();
        i32 mode = static_cast<i32>(m_renderSettings.debugView);
        if (m_ui.combo("##viewmode", mode, modes)) m_renderSettings.debugView = static_cast<render::DebugView>(mode);
        m_ui.endPanel();
        m_ui.endPanel();
    }

    // =================================================================================
    // Outliner
    // =================================================================================
    void EditorApp::drawOutlinerNode(EntityId e, const std::string& filter)
    {
        ecs::Registry& reg = m_scene.registry();
        if (!m_playing && reg.has<StreamedComponent>(e)) return;  // T25.4: of another level
        if (reg.has<PieceComponent>(e) && !isSelected(e)) return;  // T25.9: hundreds of them; one that is clicked in the view has a row
        const u64 uuid = m_scene.uuid(e);
        static const std::vector<EntityId> kNone;
        const auto& children = !m_playing && reg.has<LevelPartComponent>(e) && std::ranges::all_of(m_scene.childrenOf(e), [&](EntityId c) { return reg.has<StreamedComponent>(c); }) ? kNone : m_scene.childrenOf(e);
        ui::Icon icon = ui::Icon::Folder;
        if (reg.has<LightComponent>(e)) icon = ui::Icon::Light;
        else if (reg.has<CameraComponent>(e)) icon = ui::Icon::Camera;
        else if (reg.has<MeshRendererComponent>(e)) icon = ui::Icon::Cube;
        else if (reg.has<EnvironmentComponent>(e)) icon = ui::Icon::Eye;

        m_ui.pushId(uuid);
        bool clicked = false;
        const bool flat = !filter.empty();
        const bool open = m_ui.treeNode(m_scene.name(e), nodeId(uuid), isSelected(e), flat || children.empty(), clicked, children.size() <= 64, icon);
        const ui::ItemState row = m_ui.lastItem();
        const platform::InputState& in = m_window->input();

        m_rowsNow.push_back(uuid);
        const bool onEye = outlinerEye(e, row);  // T25.3
        if (clicked && !onEye)
        {
            if (in.shift && m_scene.isValid(m_selected))
            {
                const auto a = std::ranges::find(m_rows, m_scene.uuid(m_selected)), b = std::ranges::find(m_rows, uuid);
                std::vector<EntityId> list;
                if (a != m_rows.end() && b != m_rows.end()) for (auto i = (std::min)(a, b); i <= (std::max)(a, b); ++i) list.push_back(m_scene.findByUuid(*i));
                if (a > b) std::ranges::reverse(list);
                selectAll(list);
            }
            else if (in.ctrl) selectMore(e);
            else if (!isSelected(e)) select(e);
        }
        if (row.hovered && in.mouseReleased[0] && !in.ctrl && !in.shift && !onEye && isSelected(e) && !m_also.empty() && m_dragEntity == e) select(e);  // of several: this one, unless they are dragged
        if (row.hovered && in.mousePressed[0] && !onEye) m_dragEntity = e;
        if (row.doubleClicked) { select(e); focusSelection(); }
        // Drop target: reparent the dragged entity under this one.
        if (row.hovered && in.mouseReleased[0] && m_scene.isValid(m_dragEntity) && m_dragEntity != e && !m_scene.isAncestor(m_dragEntity, e))
        {
            beginEdit("Reparent");
            const std::vector<EntityId> list = isSelected(m_dragEntity) ? selection() : std::vector{ m_dragEntity };
            for (const EntityId d : list) if (d != e) m_scene.setParent(d, e, true);
            m_scene.updateTransforms();
            m_dragEntity = ecs::kNullEntity;
        }
        if (row.hovered && m_scene.isValid(m_dragEntity) && m_dragEntity != e && in.mouseDown[0])
        {
            m_ui.draw().rect(row.rect, m_ui.style().accent);
        }

        if (m_ui.beginContextPopup("##ctx"))
        {
            if (!isSelected(e)) select(e);
            if (m_ui.menuItem("Focus", "F")) focusSelection();
            if (m_ui.menuItem("Duplicate", "Ctrl+D")) duplicateSelection();
            if (m_ui.menuItem("Delete", "Del")) deleteSelection();
            if (m_ui.menuItem("Group", "Ctrl+G")) groupSelection();
            if (const auto* s = m_scene.isValid(e) ? reg.tryGet<EditorStateComponent>(e) : nullptr; m_ui.menuItem("Ungroup", "Ctrl+Shift+G", false, s && s->group)) ungroupSelection();
            if (m_ui.menuItem("Drop to the Floor", "End")) dropSelection();
            if (!m_scene.isValid(e)) { m_ui.endPopup(); if (open) m_ui.treePop(); m_ui.popId(); return; }
            if (m_ui.menuItem("Unparent", {}, false, m_scene.isValid(m_scene.parentOf(e))))
            {
                beginEdit("Unparent");
                m_scene.setParent(e, ecs::kNullEntity, true);
            }
            m_ui.separator();
            drawClassMenuItems(e);
            const EntityId pfRoot = world::findPrefabRoot(m_scene, e);
            if (m_ui.menuItem("Save as Prefab"))
            {
                beginEdit("Create Prefab");
                (void)world::createPrefabFromEntity(m_scene, e, *m_assets, m_scene.name(e));
                notify(std::format("Saved prefab '{}'", m_scene.name(e)));
            }
            if (m_scene.isValid(pfRoot))
            {
                if (m_ui.menuItem("Apply Overrides to Prefab"))
                {
                    beginEdit("Apply Prefab");
                    if (world::applyPrefabOverrides(m_scene, pfRoot, *m_assets)) notify("Applied overrides to prefab");
                }
                if (m_ui.menuItem("Revert Prefab Instance"))
                {
                    beginEdit("Revert Prefab");
                    select(world::revertPrefabInstance(m_scene, pfRoot, *m_assets));
                    notify("Reverted prefab instance");
                }
                if (m_ui.menuItem("Unpack Prefab"))
                {
                    beginEdit("Unpack Prefab");
                    world::unpackPrefab(m_scene, pfRoot);
                    notify("Unpacked prefab");
                }
            }
            m_ui.separator();
            m_ui.textDim("Create child");
            drawCreateMenuItems(e);
            m_ui.endPopup();
        }

        if (open)
        {
            const std::vector<EntityId> copy = children;  // the list may change while drawing
            for (EntityId c : copy)
            {
                if (m_scene.isValid(c)) drawOutlinerNode(c, filter);
            }
            m_ui.treePop();
        }
        m_ui.popId();
    }

    void EditorApp::drawOutliner(const Rect& r)
    {
        const ui::Style& st = m_ui.style();
        m_ui.beginPanel("OutlinerPanel", r, false, st.panelBg);
        m_ui.heading(std::format("Outliner   ({} entities)", m_scene.entityCount()));
        m_ui.inputText("##outlinerFilter", m_outlinerFilter, true);
        if (m_outlinerFilter.empty())
        {
            const Rect fr = m_ui.lastItem().rect;
            m_ui.drawText(m_ui.draw(), { fr.x + st.framePadding * 2, fr.y + st.framePadding }, "Search...", st.textDim);
        }
        if (m_ui.button("+ Create##outliner", { m_ui.availableWidth(), 0 })) m_ui.openPopup("##createRoot");
        if (m_ui.beginPopup("##createRoot"))
        {
            drawCreateMenuItems(ecs::kNullEntity);
            m_ui.endPopup();
        }

        drawLayers();  // T25.3
        m_rows.swap(m_rowsNow);
        m_rowsNow.clear();
        m_ui.beginChild("##tree", { 0, 0 }, false);
        if (m_outlinerFilter.empty())
        {
            for (EntityId e : m_scene.roots()) drawOutlinerNode(e, {});
        }
        else
        {
            const std::vector<EntityId> all = m_scene.registry().entities();
            for (EntityId e : all)
            {
                if (m_scene.isValid(e) && containsNoCase(m_scene.name(e), m_outlinerFilter)) drawOutlinerNode(e, m_outlinerFilter);
            }
        }
        // Space below the tree: drop to unparent, right-click to create.
        const Rect rest = m_ui.contentRegion();
        const Rect empty{ rest.x, rest.y, rest.w, (std::max)(rest.h, m_ui.frameHeight() * 2) };
        m_ui.allocate(empty.w, empty.h);
        const platform::InputState& in = m_window->input();
        if (m_ui.isHovering(empty))
        {
            if (in.mouseReleased[0] && m_scene.isValid(m_dragEntity) && m_scene.isValid(m_scene.parentOf(m_dragEntity)))
            {
                beginEdit("Unparent");
                const std::vector<EntityId> list = isSelected(m_dragEntity) ? selection() : std::vector{ m_dragEntity };
                for (const EntityId d : list) m_scene.setParent(d, ecs::kNullEntity, true);
            }
            if (in.mousePressed[0]) select(ecs::kNullEntity);
            if (in.mousePressed[1]) m_ui.openPopup("##emptyCtx");
        }
        if (m_ui.beginPopup("##emptyCtx"))
        {
            drawCreateMenuItems(ecs::kNullEntity);
            m_ui.endPopup();
        }
        m_ui.endChild();
        m_ui.endPanel();

        if (!m_window->input().mouseDown[0]) m_dragEntity = ecs::kNullEntity;
        else if (m_scene.isValid(m_dragEntity) && m_ui.anyItemActive())
        {
            m_ui.drawText(m_ui.draw(), { in.mouseX + 14, in.mouseY + 6 }, m_scene.name(m_dragEntity), st.accent);
        }
    }

    // =================================================================================
    // Inspector
    // =================================================================================
    bool EditorApp::drawAssetPicker(const std::string& label, reflect::AssetRef& ref, reflect::AssetKind kind)
    {
        const std::vector<u64>* list = nullptr;
        switch (kind)
        {
            case reflect::AssetKind::Mesh:          list = &m_assets->meshes(); break;
            case reflect::AssetKind::Material:      list = &m_assets->materials(); break;
            case reflect::AssetKind::Texture:       list = &m_assets->textures(); break;
            case reflect::AssetKind::Skeleton:      list = &m_assets->skeletons(); break;
            case reflect::AssetKind::AnimClip:      list = &m_assets->animClips(); break;
            case reflect::AssetKind::AnimGraph:     list = &m_assets->animGraphs(); break;
            case reflect::AssetKind::Effect:        list = &m_assets->effects(); break;
            case reflect::AssetKind::Audio:         list = &m_assets->audioClips(); break;
            case reflect::AssetKind::Sound:         list = &m_assets->sounds(); break;
            case reflect::AssetKind::Sprite:        list = &m_assets->sprites(); break;
            case reflect::AssetKind::Weather:       list = &m_assets->weathers(); break;
            case reflect::AssetKind::Script:        list = &m_assets->scripts(); break;
            case reflect::AssetKind::Prefab:        list = &m_assets->prefabs(); break;
            case reflect::AssetKind::Class:         list = &m_assets->entityClasses(); break;
            case reflect::AssetKind::MaterialGraph: list = &m_assets->materialGraphs(); break;
            default:                                list = &m_assets->meshes(); break;
        }
        std::vector<u64> meshes;
        if (list == &m_assets->meshes())
        {
            for (const u64 id : *list)
                if (const auto* m = m_assets->mesh(id); m && !m->rayOnly && (id == ref.id || !m->path.starts_with("generated://building/"))) meshes.push_back(id);
            list = &meshes;
        }
        std::vector<std::string> names;
        names.reserve(list->size() + 1);
        names.emplace_back("(none)");
        i32 current = 0;
        for (usize i = 0; i < list->size(); ++i)
        {
            names.push_back(m_assets->nameOf((*list)[i]));
            if ((*list)[i] == ref.id) current = static_cast<i32>(i + 1);
        }
        if (m_ui.combo(label, current, names))
        {
            ref.id = current == 0 ? 0 : (*list)[static_cast<usize>(current - 1)];
            return true;
        }
        if (kind == reflect::AssetKind::Texture)  // T26.8
        {
            m_ui.pushId(label);
            const bool ask = m_ui.button("From File...", { m_ui.availableWidth(), 0 });
            m_ui.popId();
            m_ui.tooltip("PNG, JPG, TGA, BMP, or a light's measured profile (.ies). A file from elsewhere is copied to Content/Textures, profiles to Content/Lights.");
            if (ask)
                if (const auto file = m_window->openFileDialog(L"Picture or light profile\0*.png;*.tga;*.bmp;*.jpg;*.jpeg;*.ies\0All files\0*.*\0"))
                    if (const std::string path = importImage(*file, world::isLightProfile(*file) ? "Content/Lights/" : "Content/Textures/"); !path.empty())
                    {
                        if (const u64 id = m_assets->resolve(path, kind); id != 0 && id != ref.id) { ref.id = id; return true; }
                    }
        }
        return false;
    }

    bool EditorApp::drawField(const reflect::FieldInfo& f, void* data, u64 ownerKey)
    {
        using reflect::FieldType;
        if (f.hidden) return false;
        const std::string label = f.label + "##" + f.name;
        bool changed = false;
        if (f.isArray)  // T21.1
        {
            void* array = static_cast<u8*>(data) + f.offset;
            if (f.choices == "look.changes")  // T26.2
            {
                m_ui.pushId(f.name);
                changed = drawLookChanges(*static_cast<std::vector<std::string>*>(array));
                m_ui.popId();
                return changed;
            }
            const usize count = reflect::arraySize(f, array);
            m_ui.pushId(f.name);
            if (m_ui.collapsingHeader(f.label + "##array", false))
            {
                m_ui.indent(4.0f * m_ui.style().scale);
                m_ui.textDim(count == 1 ? std::string("1 entry") : std::format("{} entries", count));
                reflect::FieldInfo element = reflect::elementOf(f);
                usize gone = count;
                for (usize i = 0; i < count; ++i)
                {
                    m_ui.pushId(static_cast<u64>(i));
                    element.label = std::to_string(i);
                    changed |= drawField(element, reflect::arrayAt(f, array, i), ownerKey ^ (0x51ull + i));
                    if (m_ui.button("Remove")) gone = i;
                    m_ui.popId();
                }
                if (gone < count) { reflect::arrayErase(f, array, gone); changed = true; }
                if (m_ui.button("Add")) { reflect::arrayResize(f, array, count + 1); changed = true; }
                m_ui.unindent(4.0f * m_ui.style().scale);
            }
            m_ui.popId();
            if (!f.tooltip.empty()) m_ui.tooltip(f.tooltip);
            return changed;
        }
        switch (f.type)
        {
            case FieldType::Bool: changed = m_ui.checkbox(label, f.ref<bool>(data)); break;
            case FieldType::Int: changed = m_ui.dragInt(label, f.ref<i32>(data), f.speed, static_cast<i32>(f.min), static_cast<i32>(f.max)); break;
            case FieldType::UInt:
            {
                if (f.choices == "physics.layers")  // T25.1: by name
                {
                    const physics::PhysicsRules& rules = m_game->project.physics;
                    std::vector<std::string> names;
                    std::vector<u32> which;
                    i32 at = -1;
                    for (u32 l = 0; l < physics::kLayers; ++l)
                        if (!rules.layers[l].empty() || l == f.ref<u32>(data)) { if (l == f.ref<u32>(data)) at = static_cast<i32>(which.size()); which.push_back(l); names.push_back(rules.layers[l].empty() ? std::format("Layer {}", l) : rules.layers[l]); }
                    if (m_ui.combo(label, at, names) && at >= 0) { f.ref<u32>(data) = which[static_cast<usize>(at)]; changed = true; }
                    break;
                }
                i32 v = static_cast<i32>(f.ref<u32>(data));
                if (m_ui.dragInt(label, v, f.speed, (std::max)(0, static_cast<i32>(f.min)), static_cast<i32>(f.max)))
                {
                    f.ref<u32>(data) = static_cast<u32>((std::max)(0, v));
                    changed = true;
                }
                break;
            }
            case FieldType::Float: changed = m_ui.dragFloat(label, f.ref<f32>(data), f.speed, f.min, f.max); break;
            case FieldType::Vec3: changed = m_ui.dragFloat3(label, f.ref<Vec3>(data), f.speed, f.min, f.max); break;
            case FieldType::Color: changed = m_ui.colorEdit(label, f.ref<Vec3>(data)); break;
            case FieldType::DVec3: changed = m_ui.dragDouble3(label, f.ref<DVec3>(data), f.speed, f.min, f.max); break;
            case FieldType::Rotation:
            {
                // Euler angles are cached per field so dragging through gimbal regions stays stable.
                Quat& q = f.ref<Quat>(data);
                const u64 key = ownerKey ^ (static_cast<u64>(f.offset) * 0x9E3779B97F4A7C15ull);
                auto it = m_eulerCache.find(key);
                Vec3 euler = q.toEulerDegrees();
                if (it != m_eulerCache.end())
                {
                    const Quat cq = Quat::fromEulerDegrees(it->second);
                    const f32 dot = std::abs(cq.x * q.x + cq.y * q.y + cq.z * q.z + cq.w * q.w);
                    if (dot > 0.99999f) euler = it->second;
                }
                if (m_ui.dragFloat3(label, euler, 0.5f))
                {
                    q = Quat::fromEulerDegrees(euler).normalized();
                    changed = true;
                }
                m_eulerCache[key] = euler;
                break;
            }
            case FieldType::String:
                if (f.choices == "physics.materials")  // T25.1
                {
                    std::string& now = f.ref<std::string>(data);
                    std::vector<std::string> names{ "As the Rigid Body" };
                    for (const physics::PhysicsMaterial& m : m_game->project.physics.materials) names.push_back(m.name);
                    i32 at = 0;
                    for (usize i = 1; i < names.size(); ++i) if (names[i] == now) at = static_cast<i32>(i);
                    if (at == 0 && !now.empty()) { names.push_back(now + " (gone)"); at = static_cast<i32>(names.size()) - 1; }
                    if (m_ui.combo(label, at, names) && (at == 0 || names[static_cast<usize>(at)].find(" (gone)") == std::string::npos)) { now = at == 0 ? std::string() : names[static_cast<usize>(at)]; changed = true; }
                    break;
                }
                changed = m_ui.inputText(label, f.ref<std::string>(data)); break;
            case FieldType::Entity:  // T21.1: by name
            {
                reflect::EntityRef& ref = f.ref<reflect::EntityRef>(data);
                const EntityId target = m_scene.find(ref);
                std::string name = m_scene.isValid(target) ? m_scene.name(target) : std::string();
                if (m_ui.inputText(label, name))
                {
                    const EntityId named = name.empty() ? ecs::kNullEntity : m_scene.findByName(name);
                    if (name.empty() || m_scene.isValid(named))
                    {
                        ref.uuid = name.empty() ? 0 : m_scene.uuid(named);
                        changed = true;
                    }
                }
                break;
            }
            case FieldType::Asset: changed = drawAssetPicker(label, f.ref<reflect::AssetRef>(data), f.assetKind); break;
            case FieldType::Enum:
            {
                i32& v = f.ref<i32>(data);
                changed = m_ui.combo(label, v, f.enumNames);
                break;
            }
        }
        if (!f.tooltip.empty()) m_ui.tooltip(f.tooltip);
        return changed;
    }

    void EditorApp::drawComponent(const reflect::TypeInfo& type, void* data, bool removable, bool& removed)
    {
        const u64 owner = m_scene.uuid(m_selected) ^ std::hash<std::string>{}(type.name);
        m_ui.pushId(type.name);
        if (m_ui.collapsingHeader(type.displayName, true, removable ? &removed : nullptr))
        {
            m_ui.indent(4.0f * m_ui.style().scale);
            bool changed = false;
            const DVec3 before = type.name == "Transform" ? m_scene.transform(m_selected).position : DVec3{};
            for (const reflect::FieldInfo& f : type.fields)
            {
                if (!drawTrackedField(type, f, data, owner)) continue;
                changed = true;
                if (m_also.empty() || data != type.get(m_scene.registry(), m_selected)) continue;  // T25.3: the others too
                for (const EntityId e : selection())
                    if (void* other = e != m_selected ? type.get(m_scene.registry(), e) : nullptr)
                    {
                        if (type.name == "Transform" && f.name == "position") m_scene.transform(e).position += m_scene.transform(m_selected).position - before;
                        else reflect::copyValue(f, static_cast<u8*>(other) + f.offset, static_cast<const u8*>(data) + f.offset);
                    }
            }
            if (changed)
            {
                beginEdit("Edit Property");
                if (type.name == "Transform") m_scene.updateTransforms();
            }
            m_ui.unindent(4.0f * m_ui.style().scale);
            m_ui.spacing(2.0f);
        }
        m_ui.popId();
    }

    void EditorApp::drawMaterialEditor(u64 materialId)
    {
        content::MaterialAsset* mat = m_assets->material(materialId);
        if (!mat) return;
        const reflect::TypeInfo& type = content::AssetDatabase::materialType();
        m_ui.pushId(materialId);
        const Rect sw = m_ui.allocate(m_ui.availableWidth(), m_ui.frameHeight() * 1.5f);
        m_ui.draw().gradientV(sw, toDisplay(mat->baseColor + mat->emissive * mat->emissiveIntensity * 0.2f), toDisplay(mat->baseColor * 0.35f));
        m_ui.draw().rect(sw, m_ui.style().border);
        m_ui.drawText(m_ui.draw(), { sw.x + 6, sw.y + 4 }, std::format("{}   ({})", mat->name, mat->path), rgba(255, 255, 255));
        bool changed = false;
        for (const reflect::FieldInfo& f : type.fields) changed |= drawField(f, mat, materialId);
        if (changed) beginEdit("Edit Material");
        m_ui.popId();
    }

    // T24.2: why the selected character does what it does. Without a game running: whether its plan can be read.
    void EditorApp::drawMindSection()
    {
        auto* c = m_scene.registry().tryGet<MindComponent>(m_selected);
        if (!c) return;
        const u32 good = rgba(110, 235, 140), bad = rgba(255, 110, 100);
        if (!m_playing)
        {
            const content::ScriptAsset* a = c->plan.isValid() ? m_assets->script(c->plan.id) : nullptr;
            std::string error;
            if (!a) m_ui.text("Mind: choose a plan (.achplan)", bad);
            else if (!mind::readPlan(a->source, error)) m_ui.text(std::format("{}: {}", a->name, error), bad);
            else m_ui.text(std::format("{}: the plan is fine", a->name), good);
            if (a && m_ui.button("Open Plan", { m_ui.availableWidth(), 0 })) openTextFile(a->path);
            if (!a && m_ui.button("New Plan", { m_ui.availableWidth(), 0 }))
                if (const std::string made = newLogicFile(m_scene.name(m_selected), LogicFile::Plan); !made.empty())
                {
                    beginEdit("New Plan");
                    c->plan.id = m_assets->resolve(made, reflect::AssetKind::Script);
                }
            if (!a) m_ui.tooltip("A text file in Content/Classes; changes take effect while the game runs.");
            m_ui.spacing();
            return;
        }
        mind::MindSystem::Why w;
        if (!m_minds.why(m_selected, w) || !m_ui.collapsingHeader("Why It Does This##mind", true)) return;
        if (!w.error.empty()) m_ui.text(w.error, bad);
        m_ui.text(w.task.empty() ? std::string("does nothing") : w.task + (w.turn ? "  (it is its turn)" : ""), good);
        if (!w.reason.empty()) m_ui.textDim("because " + w.reason);
        std::string next;
        for (const std::string& n : w.next) next += (next.empty() ? "then " : ", ") + n;
        if (!next.empty()) m_ui.textDim(next);
        m_ui.spacing();
        for (const mind::Thought::Line& l : w.lines)
            m_ui.text(std::string(l.depth * 3, ' ') + (l.kind == mind::Thought::Line::Kind::Taken ? "+ " : "- ") + l.text, l.kind == mind::Thought::Line::Kind::Taken ? m_ui.style().text : m_ui.style().textDim);
        if (m_ui.collapsingHeader("What It Knows##mind", false))
            for (const auto& [name, value] : w.values)
            {
                const auto* s = name == "enemy" ? m_scene.registry().tryGet<SensesComponent>(m_selected) : nullptr;
                m_ui.text(std::format("{} = {}", name, s && m_scene.isValid(s->enemy) ? m_scene.name(s->enemy) : value));
            }
        if (m_ui.collapsingHeader("What It Did##mind", true))
            for (usize i = w.history.size(); i-- > 0;) m_ui.text(std::format("{:7.1f} s  {}", w.history[i].time, w.history[i].text), i + 1 == w.history.size() ? m_ui.style().text : m_ui.style().textDim);
        m_ui.spacing();
    }

    void EditorApp::drawInspector(const Rect& r)
    {
        const ui::Style& st = m_ui.style();
        m_ui.beginPanel("InspectorPanel", r, false, st.panelBg);
        static const std::vector<std::string> tabs{ "Inspector", "Render Settings|Render", "Rig", "Clothing", "Build" };
        m_ui.tabBar("##rightTabs", tabs, m_rightTab);
        m_ui.beginChild("##inspectorBody", { 0, 0 }, false);
        if (m_rightTab == 1)
        {
            m_ui.endChild();
            m_ui.endPanel();
            drawRenderSettings(r);
            return;
        }
        if (m_rightTab == kRigTab)  // T23.3
        {
            drawRigPanel();
            m_ui.endChild();
            m_ui.endPanel();
            return;
        }
        if (m_rightTab == kClothTab)  // T23.2
        {
            drawClothPanel();
            m_ui.endChild();
            m_ui.endPanel();
            return;
        }

        if (m_rightTab == kBuildTab)  // T25.3
        {
            drawBuildPanel();
            m_ui.endChild();
            m_ui.endPanel();
            return;
        }

        ecs::Registry& reg = m_scene.registry();
        if (m_scene.isValid(m_selected))
        {
            m_ui.pushId(m_scene.uuid(m_selected));
            if (!m_also.empty()) m_ui.text(std::format("{} selected; changes go to all of them", m_also.size() + 1), st.accent);
            std::string name = m_scene.name(m_selected);
            if (m_ui.inputText("##name", name, true) && !name.empty())
            {
                m_scene.name(m_selected) = name;
                beginEdit("Rename");
            }
            m_ui.textDim(std::format("UUID {:016X}", m_scene.uuid(m_selected)));
            m_ui.spacing();

            if (m_playing) drawMindSection();  // T24.2: what it does now comes first
            drawClassSection();                // T21.2
            if (!m_playing) drawMindSection();
            drawSplineSection();  // T25.3
            drawLevelSection();   // T25.4
            const reflect::TypeInfo* removeType = nullptr;
            for (const reflect::TypeInfo* type : reflect::TypeRegistry::instance().components())
            {
                void* data = type->get ? type->get(reg, m_selected) : nullptr;
                if (!data) continue;
                ColorGradePreset prevGradePreset = ColorGradePreset::Neutral;
                if (type->name == "Environment")
                    prevGradePreset = static_cast<EnvironmentComponent*>(data)->colorGradePreset;
                bool removed = false;
                if (type->name == "Cloth" && !static_cast<ClothComponent*>(data)->garment.empty())  // T23.2: recipe is the truth
                {
                    auto& cloth = *static_cast<ClothComponent*>(data);
                    if (m_ui.collapsingHeader("Cloth (Garment Recipe)##clothRecipeHdr", true))
                    {
                        if (m_ui.checkbox("Enabled##clothRecEn", cloth.enabled)) beginEdit("Toggle Cloth");
                        m_ui.textDim(std::format("Recipe: {}", cloth.garment));
                        m_ui.textDim(std::format("Layer {}  |  LOD {:.0f} m  |  Steps {}  |  Proxy {}",
                                                 cloth.layer, cloth.lodDistance, cloth.steps, cloth.useProxy ? "On" : "Off"));
                        if (m_ui.button("Edit in Clothing Tab##openClothTab", { m_ui.availableWidth(), 0 }))
                            m_rightTab = kClothTab;
                    }
                    continue;
                }
                drawComponent(*type, data, type->userAddable, removed);
                if (removed) removeType = type;

                if (type->name == "Environment")
                {
                    auto& ec = *static_cast<EnvironmentComponent*>(data);
                    drawWeatherSection(ec);  // T26.1
                    if (ec.colorGradePreset != prevGradePreset && ec.colorGradePreset != ColorGradePreset::Custom)
                    {
                        applyColorGradePreset(ec, ec.colorGradePreset);
                        beginEdit("Color Grade Preset");
                    }
                    if (m_ui.collapsingHeader("Color Grading Presets & Tone Curve##t145", true))
                    {
                        const f32 bw = (m_ui.availableWidth() - 8.0f) / 3.0f;
                        if (m_ui.button("Neutral##grade", { bw, 0 }))
                        {
                            applyColorGradePreset(ec, ColorGradePreset::Neutral);
                            beginEdit("Grade Preset: Neutral");
                        }
                        m_ui.sameLine(4.0f);
                        if (m_ui.button("Warm Sunset##grade", { bw, 0 }))
                        {
                            applyColorGradePreset(ec, ColorGradePreset::WarmSunset);
                            beginEdit("Grade Preset: Warm Sunset");
                        }
                        m_ui.sameLine(4.0f);
                        if (m_ui.button("Cold Storm##grade", { bw, 0 }))
                        {
                            applyColorGradePreset(ec, ColorGradePreset::ColdStorm);
                            beginEdit("Grade Preset: Cold Storm");
                        }
                        m_ui.tooltip("Switch grading preset live (bakes 32^3 RGBA16F 3D LUT on change; Neutral bypasses LUT).");

                        // Small interactive 5-point master tone curve widget (Fritsch-Carlson preview).
                        f32* pts[5] = { &ec.gradeCurveBlack, &ec.gradeCurveShadow, &ec.gradeCurveMid, &ec.gradeCurveHighlight, &ec.gradeCurveWhite };
                        const f32 cw = m_ui.availableWidth();
                        const f32 ch = 104.0f * st.scale;
                        const Rect cr = m_ui.allocate(cw, ch);
                        auto& dl = m_ui.draw();
                        dl.rectFilled(cr, st.frameBg);
                        dl.rect(cr, st.border);
                        for (int g = 1; g < 4; ++g)
                        {
                            const f32 gx = cr.x + cr.w * (g * 0.25f);
                            const f32 gy = cr.y + cr.h * (g * 0.25f);
                            dl.line({ gx, cr.y }, { gx, cr.bottom() }, ui::rgba(55, 58, 66, 120), 1.0f);
                            dl.line({ cr.x, gy }, { cr.right(), gy }, ui::rgba(55, 58, 66, 120), 1.0f);
                        }
                        dl.line({ cr.x, cr.bottom() }, { cr.right(), cr.y }, ui::rgba(110, 115, 125, 110), 1.0f);

                        // Handle dragging any of the 5 control points vertically.
                        static int s_dragCurvePt = -1;
                        const auto& inp = m_ui.input();
                        if (!inp.mouseDown[0]) s_dragCurvePt = -1;
                        if (m_ui.isHovering(cr) && inp.mousePressed[0])
                        {
                            f32 bestD = 18.0f * st.scale;
                            for (int k = 0; k < 5; ++k)
                            {
                                const f32 px = cr.x + cr.w * (k * 0.25f);
                                const f32 py = cr.bottom() - cr.h * std::clamp(*pts[k], 0.0f, 1.0f);
                                const f32 d  = std::hypot(inp.mouseX - px, inp.mouseY - py);
                                if (d < bestD) { bestD = d; s_dragCurvePt = k; }
                            }
                        }
                        if (s_dragCurvePt >= 0 && inp.mouseDown[0])
                        {
                            const f32 ny = std::clamp((cr.bottom() - inp.mouseY) / (std::max)(cr.h, 1.0f), 0.0f, 1.0f);
                            if (std::abs(*pts[s_dragCurvePt] - ny) > 1e-4f)
                            {
                                *pts[s_dragCurvePt] = ny;
                                ec.colorGradePreset = ColorGradePreset::Custom;
                                beginEdit("Edit Tone Curve");
                            }
                        }

                        // Evaluate monotone cubic Hermite spline (matches BakeLutCS) and draw curve.
                        f32 y[5] = { std::clamp(*pts[0], 0.0f, 1.0f), std::clamp(*pts[1], 0.0f, 1.0f),
                                     std::clamp(*pts[2], 0.0f, 1.0f), std::clamp(*pts[3], 0.0f, 1.0f), std::clamp(*pts[4], 0.0f, 1.0f) };
                        f32 d[4]{};
                        for (int k = 0; k < 4; ++k) d[k] = (y[k + 1] - y[k]) * 4.0f;
                        f32 m[5]{ d[0], 0.0f, 0.0f, 0.0f, d[3] };
                        for (int k = 1; k < 4; ++k) m[k] = (d[k - 1] * d[k] <= 0.0f) ? 0.0f : (2.0f * d[k - 1] * d[k]) / (d[k - 1] + d[k]);
                        auto evalC = [&](f32 x) {
                            const f32 sc = std::clamp(x, 0.0f, 1.0f) * 4.0f;
                            const int seg = (std::min)(static_cast<int>(sc), 3);
                            const f32 t = sc - static_cast<f32>(seg), t2 = t * t, t3 = t2 * t;
                            return std::clamp((2 * t3 - 3 * t2 + 1) * y[seg] + (t3 - 2 * t2 + t) * 0.25f * m[seg] +
                                              (-2 * t3 + 3 * t2) * y[seg + 1] + (t3 - t2) * 0.25f * m[seg + 1], 0.0f, 1.0f);
                        };
                        Vec2 prevP{ cr.x, cr.bottom() - cr.h * evalC(0.0f) };
                        for (int s = 1; s <= 32; ++s)
                        {
                            const f32 fx = s / 32.0f;
                            const Vec2 curP{ cr.x + cr.w * fx, cr.bottom() - cr.h * evalC(fx) };
                            dl.line(prevP, curP, st.accent, 2.0f);
                            prevP = curP;
                        }
                        for (int k = 0; k < 5; ++k)
                        {
                            const Vec2 cp{ cr.x + cr.w * (k * 0.25f), cr.bottom() - cr.h * y[k] };
                            dl.circleFilled(cp, (s_dragCurvePt == k ? 5.5f : 4.2f) * st.scale,
                                            s_dragCurvePt == k ? st.checkMark : st.text, 12);
                        }
                        if (m_ui.button("Reset Curve##t145", { m_ui.availableWidth(), 0 }))
                        {
                            ec.gradeCurveBlack = 0.00f; ec.gradeCurveShadow = 0.25f; ec.gradeCurveMid = 0.50f;
                            ec.gradeCurveHighlight = 0.75f; ec.gradeCurveWhite = 1.00f;
                            beginEdit("Reset Tone Curve");
                        }
                    }
                }

                if (type->name == "WorldMap")  // T26.15
                {
                    if (m_mapMaker.running()) m_ui.textf("Taking the picture: {} of {}", m_mapMaker.piece() + 1, m_mapMaker.pieces());
                    else if (m_ui.button("Take the Picture from Above", { m_ui.availableWidth(), 0 })) takeMap(m_selected);
                    m_ui.tooltip("Without fog, clouds and weather, in the light of 11 o'clock when the level has a time of day. It is kept in Content/Maps.");
                }
                if (type->name == "LargeTerrain")
                {
                    auto& tc = *static_cast<LargeTerrainComponent*>(data);
                    if (m_ui.button("Generate", { m_ui.availableWidth(), 0 })) tc.generate = true;
                    m_ui.tooltip("Makes the terrain from the settings above and keeps it in the derived data cache (16 km: some minutes the first time, a moment when the same settings were made before). Sculpting done so far is lost.");
                    if (tc.generator) m_ui.textf("Generating: {:.0f} %", tc.generator->progress() * 100.0f);
                    else if (tc.failed) m_ui.text("Failed: see the console");
                    else if (tc.store) m_ui.textf("{:.0f} km, {} levels, {:.0f} MB, {} sculpted tiles{}", tc.store->worldSize() / 1024.0f, tc.store->levels(), static_cast<f64>(tc.store->fileBytes()) / 1048576.0,
                                                  tc.store->editedTiles(), tc.store->unsavedEdits() ? " (not saved)" : "");
                }
                if (type->name == "Terrain")
                {
                    auto& tc = *static_cast<TerrainComponent*>(data);
                    if (tc.megatexture != TerrainMegatexture::Off)
                    {
                        if (m_ui.button("Bake Megatexture", { m_ui.availableWidth(), 0 })) tc.bakeMegatexture = true;
                        m_ui.tooltip("Bakes the terrain's layers and relief into one colour and one normal map in the derived data cache (16384: about 6 seconds, 256 MiB). Bake again after painting or sculpting.");
                        m_ui.textf("{}", tc.megatextureReady ? "Megatexture in use" : "Not baked: live layers");
                    }
                }
                if (type->name == "Morph")  // T13.6: one slider per target of the mesh
                {
                    auto& morph = *static_cast<MorphComponent*>(data);
                    const auto* mr = m_scene.registry().tryGet<MeshRendererComponent>(m_selected);
                    const content::MeshAsset* mesh = mr ? m_assets->mesh(mr->mesh.id) : nullptr;
                    if (!mesh || mesh->morphs.empty()) m_ui.textDim("The mesh of this entity has no morph targets.");
                    else for (const content::MorphTarget& t : mesh->morphs)
                    {
                        f32 w = world::authoredMorph(morph, t.name);
                        if (m_ui.sliderFloat(t.name, w, 0.0f, 1.0f)) { beginEdit("Morph Weight"); world::authorMorph(morph, t.name, w); }
                    }
                }
                if (type->name == "Cloth")  // T13.5
                {
                    auto& cloth = *static_cast<ClothComponent*>(data);
                    bool painting = m_clothPaint == m_selected;
                    if (m_ui.checkbox("Paint What Hangs", painting))
                    {
                        if (!painting) cloth.painting = false;
                        m_clothPaint = painting ? m_selected : ecs::kNullEntity;
                    }
                    m_ui.tooltip("Drag over the cloth in the viewport. Red keeps the pose, green hangs freely, between them the leash gets longer. The cloth stands still meanwhile.");
                    if (painting)
                    {
                        m_ui.dragFloat("Brush Radius (m)", m_clothBrushRadius, 0.002f, 0.01f, 5.0f);
                        m_ui.dragFloat("Brush Value", m_clothBrushValue, 0.01f, 0.0f, 1.0f);
                        m_ui.dragFloat("Brush Strength", m_clothBrushStrength, 0.01f, 0.02f, 1.0f);
                    }
                    if (!cloth.paint.empty() && m_ui.button("Remove Paint", { m_ui.availableWidth(), 0 }))
                    {
                        beginEdit("Remove Cloth Paint");
                        cloth.paint.clear();
                        ++cloth.paintRevision;
                    }
                }
                if (type->name == "AttachToBone" || type->name == "Equipment")  // T23.3: names from the rig instead of typing them
                {
                    const auto* skinned = m_scene.isValid(rigEntity()) ? m_scene.registry().tryGet<SkinnedMeshComponent>(rigEntity()) : nullptr;
                    const content::RigAsset* rig = skinned ? m_assets->rig(skinned->skeleton.id) : nullptr;
                    const bool sockets = type->name == "AttachToBone";
                    std::string& value = sockets ? static_cast<AttachToBoneComponent*>(data)->bone : static_cast<EquipmentComponent*>(data)->hides;
                    std::vector<std::string> names{ sockets ? "(a bone)" : "(none)" };
                    if (rig && sockets) for (const auto& s : rig->sockets) names.push_back(s.name);
                    if (rig && !sockets) for (const auto& g : rig->groups) names.push_back(g.name);
                    i32 at = 0;
                    for (usize i = 1; i < names.size(); ++i) if (names[i] == value) at = static_cast<i32>(i);
                    if (names.size() > 1 && m_ui.combo(sockets ? "Socket##rigSocket" : "Bone Group##rigGroup", at, names) && (at > 0 || !sockets))
                    {
                        value = at > 0 ? names[static_cast<usize>(at)] : "";
                        beginEdit(sockets ? "Choose Socket" : "Choose Bone Group");
                    }
                }
                if (type->name == "AudioSource")  // T25.6
                    if (const u64 sound = static_cast<AudioSourceComponent*>(data)->sound.id; sound && m_ui.button("Edit Sound", { m_ui.availableWidth(), 0 })) openSound(sound);
                if (type->name == "Sprite")  // T25.7
                {
                    auto& sp = *static_cast<SpriteComponent*>(data);
                    const content::SpriteAsset* a = m_assets->sprite(sp.sheet.id);
                    if (a && a->sheet && !a->sheet->animations.empty())
                    {
                        std::vector<std::string> names{ "None, One Frame" };
                        i32 at = 0;
                        for (const world::SpriteAnimation& n : a->sheet->animations) { names.push_back(n.name); if (n.name == sp.animation) at = static_cast<i32>(names.size()) - 1; }
                        if (m_ui.combo("Plays##spriteAnim", at, names)) { beginEdit("Choose Animation"); sp.animation = at ? names[static_cast<usize>(at)] : ""; sp.time = 0.0f; m_dirty = true; }
                    }
                    if (a && m_ui.button("Edit Sheet", { m_ui.availableWidth(), 0 })) openSprite(sp.sheet.id);
                }
                if (type->name == "TileMap")  // T25.7
                    if (const u64 sheet = static_cast<TileMapComponent*>(data)->sheet.id; m_assets->sprite(sheet) && m_ui.button("Paint It In The Sprites Tab", { m_ui.availableWidth(), 0 })) openSprite(sheet);
                if (type->name == "Breakable")  // T25.9
                {
                    const auto cut = m_playing ? nullptr : m_breaks.preview(m_scene, *m_assets, m_jobs, m_selected);
                    if (cut) m_ui.textDim(cut->pieces.size() < 2 ? std::string("This mesh cannot be cut.") : std::format("{} pieces of about {:.2f} m, cut in {:.0f} ms", cut->pieces.size(), cut->size, cut->milliseconds));
                    if (!m_scene.registry().has<ColliderComponent>(m_selected)) m_ui.textWrapped("It needs a Collider, or nothing can hit it.");
                }
                if (type->name == "Effect") drawEffectSection(*static_cast<EffectComponent*>(data));  // T25.5
                if (type->name == "SkinnedMesh")  // T22.4 / T23.1: Edit Anim Graph + Bone tree
                {
                    auto& sk = *static_cast<SkinnedMeshComponent*>(data);
                    if (sk.animGraph.isValid() && m_ui.button("Edit Animation Graph##editAg", { m_ui.availableWidth(), 0 }))
                        openAnimGraph(m_assets->pathOf(sk.animGraph.id));
                    const content::SkeletonAsset* skel = m_assets->skeleton(sk.skeleton.id);
                    if (skel && !skel->bones.empty() && m_ui.collapsingHeader("Bone Tree & Dynamic Bones##boneTree", true))
                    {
                        // Collect currently dynamic root bones for quick [D] badge display
                        std::vector<bool> isDynBone(skel->bones.size(), false);
                        if (const auto* db = m_scene.registry().tryGet<DynamicBonesComponent>(m_selected))
                        {
                            const auto gs = anim::deserializeDynamicBoneGroups(db->groups);
                            std::vector<std::vector<i32>> kids(skel->bones.size());
                            for (usize i = 0; i < skel->bones.size(); ++i)
                            {
                                const i32 p = skel->bones[i].parentIndex;
                                if (p >= 0 && static_cast<usize>(p) < skel->bones.size()) kids[static_cast<usize>(p)].push_back(static_cast<i32>(i));
                            }
                            auto markSub = [&](auto&& self, i32 b) -> void {
                                if (b < 0 || static_cast<usize>(b) >= isDynBone.size()) return;
                                isDynBone[static_cast<usize>(b)] = true;
                                for (const i32 c : kids[static_cast<usize>(b)]) self(self, c);
                            };
                            for (const auto& g : gs)
                                for (const std::string& rootName : g.roots) markSub(markSub, skel->findBone(rootName));
                        }

                        const usize bn = skel->bones.size();
                        drawBoneTree(*skel, [&](i32 b) { return isDynBone[static_cast<usize>(b)] ? "[D] " + skel->bones[static_cast<usize>(b)].name : skel->bones[static_cast<usize>(b)].name; }, 165.0f);

                        if (m_selectedBone >= 0 && static_cast<usize>(m_selectedBone) < bn)
                        {
                            const std::string& boneName = skel->bones[static_cast<usize>(m_selectedBone)].name;
                            m_ui.textf("Selected bone: {}", boneName);
                            const auto addGroupWithRoots = [&](std::string groupName, std::vector<std::string> rootNames, anim::DynamicBonePreset preset, bool tie, bool ring) {
                                beginEdit("Make Dynamic Bones");
                                auto* db = m_scene.registry().tryGet<DynamicBonesComponent>(m_selected);
                                if (!db) db = &m_scene.registry().emplace<DynamicBonesComponent>(m_selected);
                                auto gs = anim::deserializeDynamicBoneGroups(db->groups);
                                anim::DynamicBoneGroup ng{};
                                ng.name = std::move(groupName);
                                anim::applyDynamicBonePreset(ng, preset);
                                ng.roots       = std::move(rootNames);
                                ng.tieSideways = tie;
                                ng.closedRing  = ring;
                                gs.push_back(std::move(ng));
                                db->groups = anim::serializeDynamicBoneGroups(gs);
                                db->enabled = true;
                                anim::resetDynamicBones(*db);
                                notify(std::format("Dynamic Bones: added group '{}'", gs.back().name));
                            };

                            if (m_ui.button("Make Dynamic##makeDynOne", { m_ui.availableWidth(), 0 }))
                            {
                                addGroupWithRoots(boneName, { boneName }, anim::guessPresetForBone(boneName), false, false);
                            }
                            m_ui.tooltip("Simulate this bone and all of its children as a dynamic chain after the animation.");

                            const anim::SiblingChainSuggestion sib = anim::detectSiblingChains(*skel, m_selectedBone);
                            if (sib.boneIndices.size() >= 2)
                            {
                                const std::string tieLbl = std::format("Make Dynamic (Tie {} Siblings{})##makeDynSib",
                                    sib.boneIndices.size(), sib.closedRing ? ", Ring" : "");
                                if (m_ui.button(tieLbl, { m_ui.availableWidth(), 0 }))
                                {
                                    std::vector<std::string> rNames;
                                    rNames.reserve(sib.boneIndices.size());
                                    for (const i32 bi : sib.boneIndices) rNames.push_back(skel->bones[static_cast<usize>(bi)].name);
                                    addGroupWithRoots(sib.groupName, std::move(rNames), sib.preset, true, sib.closedRing);
                                }
                                m_ui.tooltip("Detected neighbouring sibling chains lying side by side. Adds all of them as one group with sideways ties.");
                            }
                        }
                        else
                        {
                            m_ui.textDim("Select a bone above to make its chain dynamic.");
                        }
                    }
                }
                if (type->name == "DynamicBones")  // T23.1: groups, presets, curves, live preview & bake to clip
                {
                    auto& db = *static_cast<DynamicBonesComponent*>(data);
                    const anim::DynamicBonesStats dbs = anim::lastDynamicBonesStats();
                    m_ui.textf("Sim: {} active, {} sleeping  ({:.3f} ms CPU)", dbs.activeComponents, dbs.sleepingComponents, dbs.lastCpuMs);
                    if (m_ui.button("Reset Simulation##dbReset", { m_ui.availableWidth(), 0 }))
                    {
                        anim::resetDynamicBones(db);
                    }
                    m_ui.tooltip("Snap all simulated chains back to the current animated pose.");

                    auto groups = anim::deserializeDynamicBoneGroups(db.groups);
                    bool dirtyGroups = false;
                    i32 removeGroup = -1;
                    static const std::vector<std::string> kPresetLabels{ "Custom", "Cape", "Skirt", "Coat", "Hair", "Tail", "Strap", "Chain" };

                    auto editCurve = [&](const char* label, const char* idTag, anim::ChainCurve& c, f32 mn, f32 mx, const char* tip) {
                        m_ui.text(label);
                        m_ui.tooltip(tip);
                        // Compact visual 3-point curve preview (root -> mid -> tip)
                        const Rect cr = m_ui.allocate(m_ui.availableWidth(), 28.0f * st.scale);
                        auto& dl = m_ui.draw();
                        dl.rectFilled(cr, st.frameBg);
                        dl.rect(cr, st.border, 1.0f);
                        const f32 span = (std::max)(mx - mn, 1e-4f);
                        const auto yAt = [&](f32 v) { return cr.bottom() - cr.h * std::clamp((v - mn) / span, 0.0f, 1.0f); };
                        const Vec2 p0{ cr.x + 3.0f, yAt(c.root) };
                        const Vec2 p1{ cr.x + cr.w * 0.5f, yAt(c.mid) };
                        const Vec2 p2{ cr.right() - 3.0f, yAt(c.tip) };
                        dl.line(p0, p1, st.accent, 2.0f);
                        dl.line(p1, p2, st.accent, 2.0f);
                        dl.circleFilled(p0, 3.0f, st.text, 8);
                        dl.circleFilled(p1, 3.0f, st.text, 8);
                        dl.circleFilled(p2, 3.0f, st.text, 8);

                        if (m_ui.dragFloat(std::format("  Root##{}r", idTag), c.root, (mx - mn) * 0.005f, mn, mx, "{:.2f}")) dirtyGroups = true;
                        if (m_ui.dragFloat(std::format("  Mid##{}m", idTag), c.mid, (mx - mn) * 0.005f, mn, mx, "{:.2f}")) dirtyGroups = true;
                        if (m_ui.dragFloat(std::format("  Tip##{}t", idTag), c.tip, (mx - mn) * 0.005f, mn, mx, "{:.2f}")) dirtyGroups = true;
                    };

                    for (usize gi = 0; gi < groups.size(); ++gi)
                    {
                        anim::DynamicBoneGroup& g = groups[gi];
                        bool reqRemove = false;
                        const std::string hdr = std::format("{} [{}] ({} chains)##dbg{}", g.name, anim::presetName(g.preset), g.roots.size(), gi);
                        if (m_ui.collapsingHeader(hdr, gi == 0, &reqRemove))
                        {
                            m_ui.pushId(static_cast<u64>(gi + 7000));
                            if (m_ui.checkbox("Enabled##ge", g.enabled)) dirtyGroups = true;
                            if (m_ui.inputText("Group Name##gn", g.name)) dirtyGroups = true;

                            i32 pi = static_cast<i32>(g.preset);
                            if (m_ui.combo("Preset##gp", pi, kPresetLabels))
                            {
                                anim::applyDynamicBonePreset(g, static_cast<anim::DynamicBonePreset>(pi));
                                dirtyGroups = true;
                            }
                            m_ui.tooltip("Applies tuned stiffness, damping, gravity, wind, angle limit and tie defaults for this garment/appendage type.");

                            if (m_ui.sliderFloat("Strength##gstr", g.strength, 0.0f, 1.0f, 2)) dirtyGroups = true;
                            m_ui.tooltip("0 = pure animated pose, 1 = full dynamic simulation. Script: setDynamicBoneStrength(group, v).");
                            if (m_ui.dragFloat("Wind Scale##gwm", g.windMultiplier, 0.02f, 0.0f, 4.0f, "{:.2f}")) dirtyGroups = true;
                            m_ui.tooltip("Multiplier on scene wind for this group. Script: setDynamicBoneWind(group, v).");

                            if (m_ui.checkbox("Tie Sideways##gtie", g.tieSideways)) dirtyGroups = true;
                            m_ui.tooltip("Connect corresponding depths of neighbouring chains with distance links (for skirts, coats and capes).");
                            if (g.tieSideways)
                            {
                                if (m_ui.checkbox("Closed Ring##gring", g.closedRing)) dirtyGroups = true;
                                m_ui.tooltip("Also tie the last chain back to the first chain (closed skirts and wraps).");
                                if (m_ui.sliderFloat("Side Stiffness##gss", g.sideStiffness, 0.0f, 1.0f, 2)) dirtyGroups = true;
                            }

                            if (m_ui.dragFloat("Angle Limit (deg)##gang", g.angleLimitDeg, 0.5f, 5.0f, 180.0f, "{:.0f}")) dirtyGroups = true;
                            m_ui.tooltip("Cone half-angle limit per joint relative to the animated direction (180 = free).");
                            if (m_ui.dragFloat("Air Drag##gdrg", g.drag, 0.05f, 0.0f, 15.0f, "{:.2f}")) dirtyGroups = true;
                            if (m_ui.sliderFloat("Inertia##giner", g.inertia, 0.0f, 1.0f, 2)) dirtyGroups = true;
                            m_ui.tooltip("Share of world-space character movement felt as inertia (lower reduces whip during sprints).");
                            if (m_ui.dragInt("Substeps##gsub", g.substeps, 0.2f, 1, 12)) dirtyGroups = true;
                            m_ui.tooltip("XPBD substeps per 1/60 s fixed step. More substeps = stiffer and calmer.");

                            if (m_ui.dragFloat("Radius Root (m)##grr", g.radiusRoot, 0.001f, 0.002f, 0.25f, "{:.3f}")) dirtyGroups = true;
                            if (m_ui.dragFloat("Radius Tip (m)##grt", g.radiusTip, 0.001f, 0.002f, 0.25f, "{:.3f}")) dirtyGroups = true;

                            if (m_ui.checkbox("Collide Body##gcb", g.collideBody)) dirtyGroups = true;
                            m_ui.tooltip("Push chains outside the character's automatic body capsules.");
                            if (g.collideBody)
                            {
                                if (m_ui.dragFloat("Body Margin (m)##gbm", g.bodyMargin, 0.002f, 0.0f, 0.25f, "{:.3f}")) dirtyGroups = true;
                                if (m_ui.sliderFloat("Friction##gfr", g.friction, 0.0f, 1.0f, 2)) dirtyGroups = true;
                            }
                            if (m_ui.checkbox("Collide Ground##gcg", g.collideGround)) dirtyGroups = true;
                            if (g.collideGround)
                            {
                                if (m_ui.dragFloat("Ground Offset (m)##ggo", g.groundOffset, 0.002f, 0.0f, 0.25f, "{:.3f}")) dirtyGroups = true;
                            }

                            editCurve("Stiffness Curve (Root -> Tip)", "stf", g.stiffness, 0.0f, 1.0f, "Pull toward the animated pose along the chain.");
                            editCurve("Damping Curve (Root -> Tip)", "dmp", g.damping, 0.0f, 1.0f, "Velocity damping along the chain.");
                            editCurve("Gravity Curve (Root -> Tip)", "grv", g.gravity, -1.0f, 3.0f, "Gravity scale along the chain.");
                            editCurve("Wind Curve (Root -> Tip)", "wnd", g.wind, 0.0f, 3.0f, "Wind response along the chain.");

                            // Chain roots list
                            m_ui.textf("Roots ({}):", g.roots.size());
                            i32 removeRoot = -1;
                            for (usize ri = 0; ri < g.roots.size(); ++ri)
                            {
                                if (m_ui.button(std::format("x {}##rmr{}", g.roots[ri], ri))) removeRoot = static_cast<i32>(ri);
                                if (ri + 1 < g.roots.size() && (ri & 1u) == 0u) m_ui.sameLine();
                            }
                            if (removeRoot >= 0) { g.roots.erase(g.roots.begin() + removeRoot); dirtyGroups = true; }
                            if (const auto* sk = m_scene.registry().tryGet<SkinnedMeshComponent>(m_selected))
                            {
                                const content::SkeletonAsset* skel = m_assets->skeleton(sk->skeleton.id);
                                if (skel && m_selectedBone >= 0 && static_cast<usize>(m_selectedBone) < skel->bones.size())
                                {
                                    const std::string& bnStr = skel->bones[static_cast<usize>(m_selectedBone)].name;
                                    if (std::find(g.roots.begin(), g.roots.end(), bnStr) == g.roots.end())
                                    {
                                        if (m_ui.button(std::format("+ Add Selected ({})##addr", bnStr), { m_ui.availableWidth(), 0 }))
                                        {
                                            g.roots.push_back(bnStr);
                                            dirtyGroups = true;
                                        }
                                    }
                                }
                            }
                            m_ui.popId();
                        }
                        if (reqRemove) removeGroup = static_cast<i32>(gi);
                    }
                    if (removeGroup >= 0)
                    {
                        groups.erase(groups.begin() + removeGroup);
                        dirtyGroups = true;
                    }
                    if (dirtyGroups)
                    {
                        beginEdit("Edit Dynamic Bones");
                        db.groups = anim::serializeDynamicBoneGroups(groups);
                    }

                    // Bake to Clip
                    m_ui.separator();
                    m_ui.text("Bake to Clip");
                    m_ui.dragFloat("Bake Duration (s)##bkd", m_bakeDuration, 0.05f, 0.2f, 30.0f, "{:.2f}");
                    m_ui.dragInt("Sample Rate (Hz)##bkf", m_bakeFps, 1.0f, 15, 60);
                    m_ui.checkbox("Assign Baked Clip##bka", m_bakeAssignClip);
                    m_ui.tooltip("When checked, assigns the newly baked clip to this entity's SkinnedMesh and disables simulation.");
                    if (m_ui.button("Bake to Clip##bkbtn", { m_ui.availableWidth(), 0 }))
                    {
                        static u32 s_bakeCounter = 0;
                        content::AnimClipAsset baked = anim::bakeDynamicBonesToClip(
                            m_scene, m_selected, *m_assets, m_bakeDuration, static_cast<u32>(std::clamp(m_bakeFps, 15, 60)));
                        const std::string path = std::format("generated://anim/baked_dynamic_{}", ++s_bakeCounter);
                        const u64 clipId = m_assets->addAnimClip(path, std::move(baked));
                        if (m_bakeAssignClip)
                        {
                            beginEdit("Bake Dynamic Bones to Clip");
                            if (auto* sk = m_scene.registry().tryGet<SkinnedMeshComponent>(m_selected))
                            {
                                sk->clip.id      = clipId;
                                sk->useAnimGraph = false;
                            }
                            db.enabled = false;
                        }
                        notify(std::format("Baked dynamic bones to clip '{}' ({:.2f} s @ {} Hz)", m_assets->nameOf(clipId), m_bakeDuration, m_bakeFps));
                    }
                    m_ui.tooltip("Records the animated pose plus dynamic bone motion into a new AnimClipAsset in the Asset Browser.");
                }
                if (type->name == "MeshRenderer")
                {
                    auto& mr = *static_cast<MeshRendererComponent*>(data);
                    if (mr.material.isValid() && m_ui.collapsingHeader(std::format("Material: {}##matEdit", m_assets->nameOf(mr.material.id)), false))
                    {
                        drawMaterialEditor(mr.material.id);
                        if (m_ui.button("Make Unique Copy", { m_ui.availableWidth(), 0 }))
                        {
                            const content::MaterialAsset* src = m_assets->material(mr.material.id);
                            const u64 copy = m_assets->createMaterial(src ? src->name : "Material");
                            if (content::MaterialAsset* dst = m_assets->material(copy); dst && src)
                            {
                                const std::string n = dst->name, p = dst->path;
                                const u64 id = dst->id;
                                const u32 ti = dst->tableIndex;
                                *dst = *src;
                                dst->name = n; dst->path = p; dst->id = id; dst->tableIndex = ti;
                            }
                            mr.material.id = copy;
                            beginEdit("Unique Material");
                        }
                    }
                }
            }
            if (removeType)
            {
                beginEdit("Remove Component");
                removeType->remove(reg, m_selected);
            }

            m_ui.spacing();
            if (m_scene.registry().has<RiverComponent>(m_selected) || m_scene.registry().has<LakeComponent>(m_selected))
            {
                if (m_ui.button("Carve Terrain"))
                {
                    m_scene.updateTransforms();
                    carveWater(m_scene, m_selected);
                }
                m_ui.tooltip("Permanently sculpt the bed and banks into open large terrain tiles. No undo.");
            }
            if (m_ui.button("Add Component", { m_ui.availableWidth(), 0 })) m_ui.openPopup("##addComponent");
            if (m_ui.beginPopup("##addComponent", 240.0f * st.scale))
            {
                for (const reflect::TypeInfo* type : reflect::TypeRegistry::instance().components())
                {
                    if (!type->userAddable || (type->get && type->get(reg, m_selected))) continue;
                    if (m_ui.menuItem(type->displayName))
                    {
                        beginEdit("Add Component");
                        type->add(reg, m_selected);
                        if (type->name == "MeshRenderer")
                        {
                            auto& mr = reg.get<MeshRendererComponent>(m_selected);
                            if (!mr.mesh.isValid()) mr.mesh.id = m_assets->cube;
                            if (!mr.material.isValid()) mr.material.id = m_assets->defaultMaterial;
                        }
                    }
                }
                m_ui.endPopup();
            }
            m_ui.popId();
        }
        else if (m_selectedAsset)
        {
            const reflect::AssetKind kind = m_assets->kindOf(m_selectedAsset);
            m_ui.heading(m_assets->nameOf(m_selectedAsset));
            m_ui.textDim(m_assets->pathOf(m_selectedAsset));
            m_ui.spacing();
            if (kind == reflect::AssetKind::Material)
            {
                drawMaterialEditor(m_selectedAsset);
                if (const content::MaterialAsset* m = m_assets->material(m_selectedAsset); m && m->materialGraph.id != 0)
                {
                    if (m_ui.button("Open in Material Graph Editor", { m_ui.availableWidth(), 0 }))
                    {
                        m_activeMatGraph = m->materialGraph.id;
                        m_selectedGraphNode = 0;
                        m_bottomTab = 3;
                    }
                }
                m_ui.spacing();
                m_ui.textDim("Drag the material from the Content Browser onto");
                m_ui.textDim("an object in the viewport to assign it.");
            }
            else if (kind == reflect::AssetKind::Mesh)
            {
                if (const content::MeshAsset* m = m_assets->mesh(m_selectedAsset))
                {
                    m_ui.textf("Vertices   {}", m->vertexCount);
                    m_ui.textf("Triangles  {}", m->indexCount / 3);
                    const Vec3 e = m->bounds.extents() * 2.0f;
                    m_ui.textf("Size       {:.2f} x {:.2f} x {:.2f}", e.x, e.y, e.z);
                    m_ui.spacing();
                    if (m_ui.button("Spawn in Scene", { m_ui.availableWidth(), 0 }))
                    {
                        beginEdit("Spawn");
                        const EntityId en = createPrimitive(m->name, m->id, 0);
                        m_scene.transform(en).position = m_viewports[0].camera.position + m_viewports[0].camera.forward() * 6.0f;
                        m_scene.updateTransforms();
                        select(en);
                    }
                }
            }
            else if (kind == reflect::AssetKind::Texture)
            {
                if (const content::TextureAsset* t = m_assets->texture(m_selectedAsset))
                {
                    m_ui.textf("{} x {}   {}", t->width, t->height, t->srgb ? "sRGB" : "linear");
                    const f32 w = m_ui.availableWidth();
                    const f32 h = t->width ? w * t->height / t->width : w;
                    m_ui.image(t->srv | (t->srgb ? ui::kColorPicture : 0u), { w, (std::min)(h, w * 2) });
                }
            }
            else if (kind == reflect::AssetKind::Prefab)
            {
                if (const content::PrefabAsset* pf = m_assets->prefab(m_selectedAsset))
                {
                    m_ui.textf("JSON size  {} bytes", pf->json.size());
                    m_ui.spacing();
                    if (m_ui.button("Instantiate Prefab", { m_ui.availableWidth(), 0 }))
                    {
                        beginEdit("Instantiate Prefab");
                        const DVec3 pos = m_viewports[0].camera.position + m_viewports[0].camera.forward() * 6.0f;
                        select(world::instantiatePrefab(m_scene, *m_assets, pf->id, pos));
                    }
                    m_ui.textDim("Or drag from Content Browser into Viewport.");
                }
            }
            else if (kind == reflect::AssetKind::Script)
            {
                if (const content::ScriptAsset* sc = m_assets->script(m_selectedAsset))
                {
                    std::string err;
                    const bool valid = script::ScriptRuntime::validateSource(sc->source, err);
                    m_ui.text(valid ? "Syntax: OK" : std::format("Syntax error: {}", err), valid ? rgba(110, 235, 140) : rgba(255, 110, 100));
                    m_ui.spacing();
                    m_ui.textDim(sc->source);
                }
            }
            else if (kind == reflect::AssetKind::Audio)
            {
                if (const content::AudioClipAsset* ac = m_assets->audioClip(m_selectedAsset))
                {
                    m_ui.textf("Duration   {:.2f} s ({} Hz, {} ch)", ac->durationSeconds(), ac->sampleRate, ac->channels);
                    m_ui.spacing();
                    if (m_ui.button("Play Preview", { m_ui.availableWidth(), 0 }))
                    {
                        audio::SoundCall c;
                        c.sound = ac->id; c.at = m_viewports[0].camera.position.toFloat() + m_viewports[0].camera.forward(); c.preview = true;
                        (void)m_audio.play(*m_assets, c);
                    }
                    if (!m_assets->pathOf(m_selectedAsset).contains("://") && m_ui.button("New Sound with It", { m_ui.availableWidth(), 0 })) createSound(false, { m_assets->pathOf(m_selectedAsset) });
                }
            }
            else if (kind == reflect::AssetKind::AnimClip)  // T22.1: inspectable animation clip asset
            {
                if (const content::AnimClipAsset* clip = m_assets->animClip(m_selectedAsset))
                {
                    const usize trackCount = clip->compressed.valid ? clip->compressed.tracks.size() : clip->tracks.size();
                    const usize rawBytes   = clip->compressed.valid && clip->compressed.uncompressedBytes > 0
                        ? static_cast<usize>(clip->compressed.uncompressedBytes)
                        : anim::estimateUncompressedClipBytes(*clip);
                    const usize diskBytes  = clip->compressed.valid ? clip->compressed.memoryBytes() : rawBytes;
                    m_ui.textf("Length     {:.2f} s @ {:.0f} fps ({})", clip->duration, clip->frameRate, clip->looping ? "Loop" : "Once");
                    m_ui.textf("RootMotion {}", clip->rootMotion ? (clip->rootBone.empty() ? "On (root)" : clip->rootBone) : "Off");
                    m_ui.textf("Tracks     {} bones, {} curves, {} morphs", trackCount, clip->curves.size(), clip->morphs.size());
                    if (clip->compressed.valid)
                    {
                        const f32 ratio = diskBytes > 0 ? static_cast<f32>(rawBytes) / static_cast<f32>(diskBytes) : 1.0f;
                        m_ui.textf("Size       {} B compressed (from {} B, {:.1f}x)", diskBytes, rawBytes, ratio);
                        m_ui.textf("Max Error  {:.3f} mm", clip->compressed.maxErrorMeters * 1000.0f);
                    }
                    else
                    {
                        m_ui.textf("Size       {} B (uncompressed)", rawBytes);
                    }
                    if (!clip->curves.empty())
                    {
                        m_ui.spacing();
                        m_ui.heading("Curves");
                        for (const content::FloatCurve& c : clip->curves)
                            m_ui.textf("  {} ({} keys)", c.name, c.keys.size());
                    }
                    m_ui.spacing();
                    m_ui.heading(std::format("Events ({})", clip->events.size()));
                    if (clip->events.empty()) m_ui.textDim("  None");
                    else
                    {
                        for (const content::AnimEvent& ev : clip->events)
                            m_ui.textf("  {:.2f} s  {} ({:.2f})", ev.time, ev.name, ev.value);
                    }
                    m_ui.spacing();
                    if (m_ui.button("Edit Animation", { m_ui.availableWidth(), 0 }))  // T22.2
                    {
                        const u64 id = m_selectedAsset;
                        if (m_scene.isValid(m_clip.entity)) select(m_clip.entity);
                        m_bottomTab = kClipTab;
                        editClip(id);
                    }
                    m_ui.tooltip("On the character that was selected last.");
                    drawClipRetargetSection(clip->id);
                }
            }
            else if (kind == reflect::AssetKind::Sprite)  // T25.7
            {
                if (m_ui.button("Open in the Sprites Tab", { m_ui.availableWidth(), 0 })) openSprite(m_selectedAsset);
            }
            else if (kind == reflect::AssetKind::Sound)  // T25.6
            {
                if (m_ui.button("Open in the Sound Tab", { m_ui.availableWidth(), 0 })) openSound(m_selectedAsset);
            }
            else if (kind == reflect::AssetKind::Weather)  // T26.1
            {
                (void)drawWeatherKind(m_selectedAsset);
                if (m_ui.button("Use in This Scene", { m_ui.availableWidth(), 0 })) useWeather(m_selectedAsset);
            }
            else if (kind == reflect::AssetKind::Effect)  // T25.5
            {
                if (const content::EffectAsset* a = m_assets->effect(m_selectedAsset); a && a->effect)
                    for (const vfx::Layer& l : a->effect->layers) m_ui.textf("{}  {} blocks", l.name, l.blocks.size());
                if (m_ui.button("Open in the Effect Tab", { m_ui.availableWidth(), 0 })) openEffect(m_selectedAsset);
            }
            else if (kind == reflect::AssetKind::AnimGraph)  // T22.4: inspectable animation graph asset
            {
                if (const content::AnimGraphAsset* ga = m_assets->animGraph(m_selectedAsset))
                {
                    if (ga->compiled)
                    {
                        m_ui.textf("Layers      {}", ga->compiled->layers.size());
                        m_ui.textf("States      {}", ga->compiled->states.size());
                        m_ui.textf("Transitions {}", ga->compiled->transitions.size());
                        m_ui.textf("Parameters  {}", ga->compiled->params.size());
                    }
                    else
                    {
                        m_ui.textWrapped("Compile error: " + ga->compileError, rgba(245, 115, 95));
                    }
                    m_ui.spacing();
                    if (m_ui.button("Open in Animation Graph##openAg", { m_ui.availableWidth(), 0 }))
                        openAnimGraph(ga->path);
                }
            }
        }
        else
        {
            m_ui.textDim("Select an entity in the Outliner or the viewport,");
            m_ui.textDim("or an asset in the Content Browser.");
        }
        m_ui.endChild();
        m_ui.endPanel();
    }

    void EditorApp::drawRenderSettings(const Rect& r)
    {
        // Drawn into the right panel's body area (below the tab bar).
        const ui::Style& st = m_ui.style();
        const f32 tabH = m_ui.frameHeight() + st.itemSpacing + st.padding;
        m_ui.beginPanel("RenderSettingsBody", { r.x, r.y + tabH, r.w, r.h - tabH }, true, 0);
        {
            static const std::vector<std::string> presets = [] {
                std::vector<std::string> v(render::kQualityPresetNames.begin(), render::kQualityPresetNames.end());
                v.emplace_back("Custom");
                return v;
            }();
            const auto active = render::activeQualityPreset(m_renderSettings);
            i32 preset = active ? static_cast<i32>(*active) : static_cast<i32>(render::kQualityPresets);
            if (m_ui.combo("Quality Preset", preset, presets) && preset < static_cast<i32>(render::kQualityPresets))
            {
                render::applyQualityPreset(m_renderSettings, static_cast<render::QualityPreset>(preset));
                m_drs.reset(m_renderSettings.renderScale);
            }
            m_ui.tooltip("T15.3: sets resolution, sample counts, distances and switches together. High is the default look at 67 % render scale; the editor starts at 100 % (Custom). The packaged game has the same presets in its menu (Esc). --preset low|medium|high|ultra|cinematic.");
        }
        m_ui.heading("Viewport");
        static const std::vector<std::string> modes = [] {
            std::vector<std::string> v;
            for (u32 i = 0; i < static_cast<u32>(render::DebugView::Count); ++i) v.emplace_back(render::debugViewName(static_cast<render::DebugView>(i)));
            return v;
        }();
        i32 mode = static_cast<i32>(m_renderSettings.debugView);
        if (m_ui.combo("View Mode", mode, modes)) m_renderSettings.debugView = static_cast<render::DebugView>(mode);
        m_ui.checkbox("Grid", m_renderSettings.grid);
        m_ui.checkbox("Selection Outline", m_renderSettings.selectionOutline);
        bool vsync = m_swapChain->vsync();
        if (m_ui.checkbox("VSync", vsync)) m_swapChain->setVSync(vsync);
        static const std::vector<std::string> latencyModes(std::begin(gfx::kLatencyModeNames), std::end(gfx::kLatencyModeNames));  // T15.6
        i32 latency = static_cast<i32>((std::min)(m_renderSettings.latencyMode, 2u));
        if (m_ui.combo("Latency Mode", latency, latencyModes)) m_renderSettings.latencyMode = static_cast<u32>(latency);
        m_ui.tooltip("Standard: waits for the display and the GPU first and reads mouse and keyboard afterwards. Low: only one picture in the queue, and with VSync the frame starts as late as its work allows. "
                     "Off (--no-frame-pacing): the order of older versions, input before the waits.");
        m_ui.dragFloat("Frame Limit", m_renderSettings.fpsLimit, 1.0f, 0.0f, 500.0f, "{:.0f}");
        m_ui.tooltip("Frames per second at most, 0 = no limit (--fps-limit). With VSync a limit that divides the refresh rate shows every picture for the same number of refreshes.");
        m_ui.dragFloat("Field of View", m_viewports[0].camera.fovDegrees, 0.25f, 20.0f, 120.0f, "{:.1f}");
        m_ui.dragFloat("Camera Speed", m_viewports[0].camera.speed, 0.1f, 0.25f, 400.0f, "{:.2f}");

        m_ui.spacing();
        m_ui.heading("Cinematic (T16.4)");
        bool seq = m_renderSettings.cinematicSequencer;
        if (m_ui.checkbox("Spline Camera Sequencer", seq)) m_renderSettings.cinematicSequencer = seq;
        m_ui.tooltip("Plays the --cinematic sequence: spline camera with keyframed time of day and weather (Cinematics/flyover60.json). "
                     "Off: free editor camera. --no-cinematic forces off; --capture-dir renders a PNG sequence offline at a fixed timestep.");

        m_ui.spacing();
        m_ui.heading("Geometry");
        const bool msSupported = m_device->caps().supportsMeshShaders();
        m_ui.checkbox(msSupported ? "Meshlet Pipeline" : "Meshlet Pipeline (no HW support)", m_renderSettings.meshletPipeline);
        m_ui.tooltip("Mesh-shader visibility buffer with per-meshlet frustum/cone culling and a compute material pass.");
        m_ui.checkbox("Meshlet Cone Culling", m_renderSettings.coneCulling);
        m_ui.checkbox("Occlusion Culling (two-phase Hi-Z)", m_renderSettings.occlusionCulling);
        m_ui.checkbox("Material Binning", m_renderSettings.materialBinning);
        m_ui.tooltip("Shades the visibility buffer per material and shading model: coherent waves, and each shading model uses its own compiled permutation.");
        m_ui.checkbox("Lean Shading", m_renderSettings.leanShading);
        m_ui.tooltip("T19.1: material shading runs without the code this view has no use for (debug views, weather layers, wet surfaces, skin, eyes, fur, ...), and sorts pixels by material when such models are in the scene. The picture is the same, only faster. Off: --no-lean-shading.");
        m_ui.checkbox("Fast Foliage GI", m_renderSettings.fastFoliageGi);
        m_ui.tooltip("T19.1: leaves and grass blend the four nearest light probes instead of eight. Off (--no-fast-foliage-gi): eight, as on every other surface.");
        m_ui.checkbox("Forward Binning", m_renderSettings.forwardBinning);
        m_ui.tooltip("Forward path only (--forward): culling splits the draw list per shading model, one indirect draw per compiled permutation. Off: one dynamic-branch pixel shader for every material.");
        m_ui.checkbox("Forward Depth Prepass", m_renderSettings.forwardDepthPrepass);
        m_ui.tooltip("Forward path only (--forward): draws the depth of the opaque geometry before shading, so early-Z rejects hidden pixels whatever the draw order. Costs one extra geometry pass.");
        m_ui.checkbox("Extended BRDF Lobes", m_renderSettings.extendedBrdf);
        m_ui.tooltip("Clear coat, Charlie sheen (cloth), anisotropic GGX, subsurface wrap and two-sided foliage transmission. Off: every material shades as Standard PBR.");
        m_ui.checkbox("Specular AA", m_renderSettings.specularAA);
        m_ui.tooltip("T17.2: widens highlights where the surface normal changes inside a pixel. Off by default: the temporal upscaler already averages these highlights, and measured against a 16-sample reference this makes shiny detailed surfaces brighter and less accurate.");
        m_ui.checkbox("Adaptive Shading", m_renderSettings.adaptiveShading);
        m_ui.tooltip("T15.4: where last frame's picture was calm, only one pixel in four is shaded, another one every frame, and the temporal upscaler puts them together. View Mode \"Shading Rate\" shows these places in green. Off: --no-adaptive-shading.");
        if (m_renderSettings.adaptiveShading) m_ui.dragFloat("Calm Below (contrast)", m_renderSettings.adaptiveShadingContrast, 0.001f, 0.0f, 0.5f, "{:.3f}");
        m_ui.checkbox("Screen-Space SSS", m_renderSettings.subsurfaceScattering);
        m_ui.tooltip("Separable Burley normalized diffusion screen-space subsurface scattering (diffuse irradiance only, depth-aware) and thin-object transmission via shadow-map / texture thickness.");
        m_ui.checkbox("Eye Shading", m_renderSettings.eyeShading);
        m_ui.tooltip("T13.2: materials with the shading model Eye refract the view through the cornea onto the iris, gather light on its far side and darken the limbus. Off: a plain ball.");
        m_ui.checkbox("Skin Detail", m_renderSettings.skinShading);
        m_ui.tooltip("T13.1: Subsurface materials that ask for it get a second, sharper highlight (oil film), tiled pores (Detail Normal Map) and cavities that dim light and highlights (Thickness Map G). Off: plain Subsurface.");
        m_ui.checkbox("Translucency", m_renderSettings.translucency);
        m_ui.tooltip("Sorted forward pass for 'Translucent' materials after fog/clouds: clustered lights, shadows, per-pixel fog, refraction of a mip-chained scene copy (roughness blurs). Off: they render opaque.");
        m_ui.checkbox("Decals", m_renderSettings.decals);
        m_ui.tooltip("Deferred box-projected decals (Decal component): clustered in the light grid, applied to albedo/roughness/normal (RNM)/emissive before shading, angle fade; skip dynamic objects unless Affect Dynamic.");
        m_ui.checkbox("Parallax Occlusion", m_renderSettings.parallaxOcclusion);
        m_ui.tooltip("T8.5: ray-marched parallax occlusion for materials with a Height Map (full to 10 m, faded out by 14 m, no taps beyond) + height-based terrain splat blending. Off: flat UVs, linear splat blend.");
        m_ui.checkbox("Surface Layers", m_renderSettings.surfaceLayers);
        m_ui.tooltip("T8.7: world-space detail albedo/normal (full to 8 m, gone by 24 m) + moss/dust/snow layers on up-facing surfaces, scaled per material by Weather Layers. Off: previous image.");
        m_ui.sliderFloat("Snow Amount", m_renderSettings.snowAmount, 0.0f, 1.0f);
        m_ui.sliderFloat("Dust Amount", m_renderSettings.dustAmount, 0.0f, 1.0f);
        m_ui.sliderFloat("Moss Amount", m_renderSettings.mossAmount, 0.0f, 1.0f);
        m_ui.sliderFloat("Detail Strength", m_renderSettings.detailStrength, 0.0f, 2.0f);
        m_ui.checkbox("Particle OIT", m_renderSettings.particleOit);
        m_ui.tooltip("Weighted blended order-independent transparency (McGuire & Bavoil 2013) for premultiplied-alpha particle emitters: no sorting artefacts, approximate colour. Off: unsorted premultiplied blending.");
        m_ui.checkbox("Lit Particles", m_renderSettings.litParticles);
        m_ui.tooltip("T14.1: lights non-additive particles (smoke, mist, spray) with VSM/CSM sun shadows, clustered lights with local VSM, DDGI/sky ambient, forward Henyey-Greenstein scattering, rounded puff normals and bounds self-shadowing. Off: previous unlit/legacy look (--no-lit-particles).");
        m_ui.checkbox("Particle Fog Coupling", m_renderSettings.particleFog);
        m_ui.tooltip("T14.1: injects live smoke density and fire emission into the volumetric froxel fog (order-independent fixed-point atomics) with optical-depth conservation against billboards and soft smoke shadows. Off: previous image and cost (--no-particle-fog).");
        m_ui.checkbox("Particle Features", m_renderSettings.particleFeatures);
        m_ui.tooltip("T14.2: enables ribbons & sword trails, GPU depth-buffer collisions, 3D tiled curl noise & vortex forces, GPU top-N particle lights, event spawning, motion-vector flipbook atlases and indirect mesh particles. Off: previous image and cost (--no-particle-features).");
        m_ui.sliderFloat("Player's Brightness", m_renderSettings.brightness, 0.5f, 1.8f, 2);  // T25.10
        m_ui.tooltip("What a player sets in the menu, on the finished picture. 1: as it is, at no cost (--brightness x).");
        {
            static const std::vector<std::string> kVision{ "As They Are", "Red Is Hard to See", "Green Is Hard to See", "Blue Is Hard to See" };
            i32 vision = static_cast<i32>(m_renderSettings.colorVision);
            if (m_ui.combo("Player's Colours", vision, kVision)) m_renderSettings.colorVision = static_cast<u32>(vision);
            m_ui.tooltip("Colours that people with a colour vision deficiency can tell apart, after Machado 2009 and Fidaner 2005. As they are: at no cost (--color-vision 0..3).");
        }
        m_ui.checkbox("Combat VFX", m_renderSettings.combatVfx);
        m_ui.tooltip("T16.3: toggles combat VFX showcase layers, cracked glowing scorch decals and trauma camera shake. Off: previous image and cost (--no-combat-vfx).");
        if (m_renderSettings.particleFeatures)
        {
            if (i32 maxPl = static_cast<i32>(m_renderSettings.maxParticleLights); m_ui.dragInt("Max Particle Lights", maxPl, 1.0f, 0, 64))
                m_renderSettings.maxParticleLights = static_cast<u32>(maxPl);
            m_ui.tooltip("Maximum GPU-selected particle lights appended to clustered lights per frame (0..64, faded by rank).");
        }
        m_ui.checkbox("Mesh LODs", m_renderSettings.meshLod);
        m_ui.tooltip("Picks each instance's coarsest LOD whose geometric error projects below the threshold.");
        m_ui.dragFloat("LOD Error (px)", m_renderSettings.lodErrorPixels, 0.02f, 0.1f, 16.0f, "{:.2f}");
        m_ui.checkbox("Cluster LOD", m_renderSettings.clusterLod);
        m_ui.tooltip("T10.3: meshes with a cluster hierarchy (cooked .achmesh v2, --cluster-field) draw, per view, the clusters whose simplification error is just below the threshold: detail follows the screen, without seams. Shadows use a cut picked per instance. Off = --no-cluster-lod: full-detail meshlets.");
        m_ui.dragFloat("Cluster Error (px)", m_renderSettings.clusterLodPixels, 0.02f, 0.1f, 16.0f, "{:.2f}");
        m_ui.checkbox("Impostor Cards", m_renderSettings.impostorCards);
        m_ui.tooltip("T16.8: impostors are drawn as cards with parallax inside, and the depth test rejects the hidden ones before they are shaded. A forest in the distance costs a fraction. Off = every pixel finds its own depth, as before.");
        m_ui.dragFloat("Plant Error (x)", m_renderSettings.foliageLodScale, 0.05f, 0.25f, 32.0f, "{:.2f}");
        m_ui.tooltip("T16.8: plants with a cluster hierarchy may be off by this many times the cluster error. Among leaves and needles it does not show, and a forest draws several times fewer triangles. 1 = like everything else.");
        m_ui.checkbox("Cluster Streaming", m_renderSettings.clusterStreaming);
        m_ui.tooltip("T10.5: large meshes (.achmesh v3) keep their cluster hierarchy in 128 KiB pages on disk. The GPU reports the pages its cut wants; missing ones load in the background while coarser clusters stand in, and the least recently used ones make room in a fixed pool. Off = --no-cluster-streaming: the pool holds every page.");
        if (i32 pool = static_cast<i32>(m_renderSettings.clusterPoolMB); m_ui.dragInt("Cluster Pool (MiB)", pool, 1.0f, 16, 2048)) m_renderSettings.clusterPoolMB = static_cast<u32>(pool);
        m_ui.checkbox("Memory Budget", m_renderSettings.vramBudget);
        m_ui.tooltip("T15.5: texture, terrain and cluster pools share the video memory Windows allows this program. When even their minimum does not fit, quality steps down (shadow cache, render scale and fog, reflections) and comes back later. Off: every pool uses its configured size.");
        if (i32 mb = static_cast<i32>(m_renderSettings.vramBudgetMB); m_ui.dragInt("Video Memory Limit (MiB, 0 = auto)", mb, 16.0f, 0, 32768)) m_renderSettings.vramBudgetMB = static_cast<u32>(mb);
        m_ui.checkbox("Impostors", m_renderSettings.impostors);
        m_ui.tooltip("T10.6: foliage and mesh renderers with Impostor ticked turn into octahedral impostors (12 x 12 baked views with depth) where an atlas texel covers a render pixel, with a dithered cross-fade. The editor bakes them once into the derived data cache; packaging stores them. Visibility-buffer path, perspective views. Off = --no-impostors: meshes at every distance.");
        m_ui.checkbox("Cut-Out Materials", m_renderSettings.cutouts);
        m_ui.tooltip("T16.7: materials with Cut Out ticked (leaves, grass cards, torn cloth) have holes where the alpha of their texture is below a half and show both sides, in the picture, in shadows and for rays. Off: they are solid");
        m_ui.checkbox("Software Raster", m_renderSettings.swRaster);
        m_ui.tooltip("T10.4: clusters whose triangles project to a couple of pixels or less are drawn by a compute rasterizer (64-bit depth | id atomics) instead of the mesh shader. It runs only while enough triangles qualify (--sw-raster-min-tris, default 1M; 0 = always), since at 1-2 px the hardware rasterizer is as fast and the extra passes cost about 0.04 ms. Visibility-buffer path, perspective views. Off = --no-sw-raster.");
        m_ui.dragFloat("Software Raster Max Triangle (px)", m_renderSettings.swRasterPixels, 0.05f, 0.0f, 8.0f, "{:.2f}");

        m_ui.spacing();
        m_ui.heading("Anti-Aliasing & Upscaling");
        m_ui.checkbox("Temporal AA", m_renderSettings.taa);
        m_ui.tooltip("Jittered rendering resolved over time (TAAU). Required for render scales below 100%.");
        bool enhancedUp = !m_renderSettings.legacyTaau;
        if (m_ui.checkbox("Enhanced Upscaler (T14.7)", enhancedUp)) m_renderSettings.legacyTaau = !enhancedUp;
        m_ui.tooltip("T14.7: Lanczos-2 perceptual reconstruction, scale-adaptive Halton jitter, depth+motion disocclusion, reactive mask (particles & translucency), and thin-geometry temporal stability lock. Off = --legacy-taau (bit-exact previous TAAU).");
        m_ui.checkbox("Dynamic Resolution", m_renderSettings.dynamicResolution);
        m_ui.tooltip("T14.7: automatically adjusts internal render scale in 2% steps (50%-100%) to hold the target GPU graphics frame span with hysteresis. Off by default (--drs [targetMs]).");
        if (m_renderSettings.dynamicResolution)
        {
            m_ui.dragFloat("DRS Target (ms)", m_renderSettings.drsTargetMs, 0.1f, 4.0f, 33.3f, "{:.1f}");
            m_ui.tooltip("The frame time to hold in milliseconds (16.6 ms = 60 fps).");
            m_ui.sliderFloat("DRS Room", m_renderSettings.drsRoom, 0.0f, 0.3f);
            m_ui.tooltip("T16.8: this share of the target stays free, so that a single longer frame does not miss it. 0 aims at the target itself (--drs-room).");
        }
        f32 pct = m_renderSettings.renderScale * 100.0f;
        if (m_ui.sliderFloat("Render Scale %", pct, 50.0f, 100.0f, 0)) m_renderSettings.renderScale = std::round(pct) / 100.0f;
        m_ui.tooltip("Internal resolution; TAA upscales to the viewport resolution.");
        m_ui.sliderFloat("Sharpen", m_renderSettings.sharpen, 0.0f, 1.0f);

        m_ui.spacing();
        m_ui.heading("Exposure & Bloom");
        m_ui.checkbox("Auto Exposure", m_renderSettings.autoExposure);
        m_ui.checkbox("Local Exposure", m_renderSettings.localExposure);
        m_ui.tooltip("Dark regions of the picture come up a little and bright ones down, texture keeps its contrast. How far: Lift Dark Regions and Lower Bright Regions of the Environment.");
        m_ui.tooltip("Histogram metering. The Environment's Exposure EV acts as compensation.");
        m_ui.dragFloat("Min Luminance", m_renderSettings.minLuminance, 0.005f, 0.001f, 10.0f, "{:.3f}");
        m_ui.dragFloat("Max Luminance", m_renderSettings.maxLuminance, 0.5f, 0.1f, 10000.0f, "{:.1f}");
        m_ui.checkbox("Bloom", m_renderSettings.bloom);
        m_ui.sliderFloat("Bloom Intensity", m_renderSettings.bloomIntensity, 0.0f, 0.3f);
        m_ui.checkbox("Motion Blur", m_renderSettings.motionBlur);
        m_ui.tooltip("T14.3: McGuire-style tile-max -> neighbor-max -> half-res 12-tap depth-aware gather with full-res bilateral reconstruction. Runs after TAA before exposure/bloom. Off = --no-motion-blur.");
        m_ui.sliderFloat("Shutter Angle (deg)", m_renderSettings.motionBlurShutterAngle, 0.0f, 360.0f);
        m_ui.tooltip("Virtual camera shutter angle in degrees (180 = standard cinema shutter, 0.5x frame displacement).");
        m_ui.sliderFloat("Camera Motion Scale", m_renderSettings.motionBlurCameraScale, 0.0f, 2.0f);
        m_ui.sliderFloat("Object Motion Scale", m_renderSettings.motionBlurObjectScale, 0.0f, 2.0f);
        m_ui.checkbox("Depth of Field", m_renderSettings.depthOfField);
        m_ui.tooltip("T14.4: physical thin-lens bokeh depth of field (half-res separated near/far gather, tile CoC dilation, hexagonal blades, cinematic mode). Off by default per Camera component; enable on the Camera entity, via cinematic keyframes or --dof. Off = --no-dof.");
        m_ui.checkbox("Color Grading & Lens", m_renderSettings.colorGrading);
        m_ui.tooltip("T14.5: 32^3 RGBA16F 3D LUT color grading (log shaper, tetrahedral lookup, baked only on change), tunable hue-preserving Filmic curve, physical camera exposure (EV100) and lens effects (flare, CA, vignette, grain). Neutral default bypasses LUT with zero cost. Off = --no-color-grading.");

        m_ui.spacing();
        m_ui.heading("Lighting & Atmosphere");
        m_ui.checkbox("Physical Sky & Aerial Perspective", m_renderSettings.atmosphere);
        m_ui.tooltip("Hillaire 2020 atmosphere: sky, sun transmittance, SH sky light and aerial perspective. Parameters live on the Environment entity.");
        m_ui.checkbox("Volumetric Fog", m_renderSettings.volumetricFog);
        m_ui.tooltip("160x90x64 froxel height fog lit by the shadowed sun, clustered lights and sky/DDGI ambient, temporally reprojected.");
        m_ui.checkbox("Night and Twilight", m_renderSettings.nightLight);
        m_ui.tooltip("With a time of day: afterglow when the sun is down, then the moon as the main light with shadows, fog and indirect light, a faint glow of the sky without a moon, and eyes that get used to the dark. Brightness: Moon Brightness and Night Sky Glow of the Environment.");
        m_ui.checkbox("God Rays", m_renderSettings.godRays);
        m_ui.tooltip("T20.1: shafts of sunlight between shadows, marched through the sun's shadow maps at half resolution. Strength and range live on the Environment entity.");
        m_ui.checkbox("Fog Temporal Amortization", m_renderSettings.fogTemporalAmortize);
        m_ui.tooltip("T17.4: updates half the fog froxels per frame (alternating slices) and takes the other half from the reprojected history, blending faster where the fog changed. Off = every froxel every frame (--no-fog-amortize).");
        m_ui.checkbox("Live Pictures", m_renderSettings.livePictures);
        m_ui.tooltip("T26.9: screens that show a camera or a film, and things in 3D in menus. Off = screens have their own material, menus no things (--no-live-pictures).");
        {
            i32 views = static_cast<i32>(m_renderSettings.livePictureViews);
            if (m_ui.dragInt("Camera Pictures a Frame", views, 0.05f, 1, 16)) m_renderSettings.livePictureViews = static_cast<u32>(views);
            m_ui.tooltip("Each one costs a view of its own. Screens take turns: whichever waited longest comes first");
        }
        m_ui.checkbox("Light Patterns", m_renderSettings.lightPatterns);
        m_ui.tooltip("T26.8: pictures and measured profiles that lights throw, and their flicker. Off = plain, steady lights (--no-light-patterns).");
        m_ui.checkbox("Local Light Shadows (VSM)", m_renderSettings.localLightShadows);
        m_ui.tooltip("T9.1: spot/point lights with Cast Shadows get one of 64 stable virtual-shadow-map slots. Pages share the sun VSM pool, are cached per light (a still scene re-renders nothing) and shadow both surfaces and volumetric fog (half-res froxel visibility). Off = local lights unshadowed (--no-local-shadows).");
        m_ui.checkbox("Fog Volumes", m_renderSettings.fogVolumes);
        m_ui.tooltip("Local Fog Volume components (box or sphere, density, albedo, edge falloff, noise) injected into the froxel fog, up to 8. Off = height fog only.");
        m_ui.checkbox("Fog Noise Texture", m_renderSettings.fogNoiseTexture);
        m_ui.tooltip("Fog density noise from a 64^3 tiling Perlin fBm texture (one trilinear tap) instead of two ALU value-noise octaves per froxel.");
        m_ui.checkbox("Ocean", m_renderSettings.ocean);
        m_ui.tooltip("Simulate and draw the Ocean component. Set sea level, wind and wave scales in the Inspector.");
        m_ui.checkbox("Rivers and Lakes", m_renderSettings.rivers);
        m_ui.tooltip("Draw inland water with current, obstacle flow and interactive ripples. Does not change terrain.");
        m_ui.checkbox("Water Shading", m_renderSettings.waterShading);
        m_ui.tooltip("Trace near reflections, refract the seabed and shade foam and wave crests. Disable for simple ocean lighting.");
        m_ui.checkbox("Underwater", m_renderSettings.underwater);
        m_ui.tooltip("T12.4: while the camera is in the sea, a river or a lake, water absorbs light, sunbeams fall through the waves and caustics move over the bed. Needs Water Shading. Off: clear view (--no-underwater).");
        m_ui.checkbox("Multithreaded Frame", m_renderSettings.multithreadedFrame);
        m_ui.tooltip("T15.1: transforms, character poses, the instance list and the command lists of long batches are worked out on several threads. Same picture, shorter CPU frame. Off: one thread (--no-mt-frame, --frame-threads N).");
        m_ui.checkbox("Entity Update Rates", m_entities.useRates);
        m_ui.tooltip("T21.1: instances of classes update every frame near the camera, less often further away and sleep beyond the class's sleep distance. Off = every one every frame.");
        m_ui.checkbox("AI (Senses, Plans)", m_renderSettings.minds);
        m_ui.tooltip("T24.2: characters with a Senses or Mind component see, hear and decide. Off = they notice nothing and do nothing by themselves (--no-ai).");
        m_ui.checkbox("Stories (Quests, Talks, Cutscenes)", m_renderSettings.stories);
        m_ui.tooltip("T24.3: quests follow the facts, 'say' and 'choice' wait for the player, cutscenes play. Off = lines and cutscenes are over at once and quests stand still (--no-story).");
        m_ui.checkbox("Show AI", m_renderSettings.showMinds);
        m_ui.tooltip("While playing: how far characters see, whom they have noticed (red: sees it, orange: believes it to be there), noises they look after (blue) and what they are doing. Select one for its reasons in the Inspector.");
        m_ui.checkbox("Navigation", m_renderSettings.navigation);
        m_ui.tooltip("T24.1: walkable ground around agents, their paths and their steps. Off = agents stand still and no ground is worked out.");
        m_ui.checkbox("Show Walkable Ground", m_renderSettings.showNavigation);
        m_ui.tooltip("Draws the ground agents can walk on (orange: costly), the ways between tiles, jumps, ladders and doors, and the path of the selected agent. There is ground only around entities with a Nav Agent.");
        m_ui.checkbox("Volumetric Clouds", m_renderSettings.volumetricClouds);
        m_ui.tooltip("Raymarched cloud layer (half resolution, temporal) with cloud shadows on the ground and in fog, and clouds in reflections / sky light. Shape, coverage and wind live on the Environment entity.");
        m_ui.checkbox("Cloud Bilateral Upsample", m_renderSettings.cloudBilateral);
        m_ui.tooltip("Joint bilateral (depth-aware) upsample of the half-res clouds: crisper cloud edges and no halo of clear sky around terrain / tree silhouettes. Off = plain bilinear.");
        m_ui.checkbox("Cloud Fly-Through", m_renderSettings.cloudFlyThrough);
        m_ui.tooltip("Clouds seen from above (march enters at the top shell) and from inside the layer (dense near steps; nearby geometry fogged through the froxel volume); the aerial perspective range grows with altitude to the horizon distance. Off = clouds only from below, 32 km aerial perspective.");
        m_ui.checkbox("Adaptive Cloud Queue", m_renderSettings.adaptiveCloudQueue);
        m_ui.tooltip("Runs the async atmosphere passes (aerial perspective, volumetric fog, cloud trace) on the graphics queue when less than ~20% of the view is geometry (15/25% hysteresis), where the async join costs more than the overlap gains. The forward path has no coverage signal and nothing left to overlap after its atmosphere passes, so it always uses the graphics queue there (T19.4). Off = always async compute.");
        m_ui.checkbox("Far Cloud Shadows", m_renderSettings.cloudShadowFar);
        m_ui.tooltip("Second cloud shadow map (256^2 over 64 km, 250 m texels) beyond the 16 km near map, so distant terrain and mountains 10-30 km out get cloud shadows. Off = near map only.");
        m_ui.checkbox("Terrain Horizon Shadows", m_renderSettings.terrainHorizonShadow);
        m_ui.tooltip("Swept-heightfield sun shadow: a 256^2 horizon map marched along the sun over the largest terrain, so mountains beyond the VSM range (past ~1.5 km) cast shadows into valleys. Off = VSM only.");
        m_ui.checkbox("Cirrus", m_renderSettings.cirrus);
        m_ui.tooltip("High ice clouds at ~9 km (cells with tails drawn out by the wind, a milky sheet towards full cover; generated once) lit by the sun through the atmosphere, behind the volumetric clouds, in the sky and the sky capture. Coverage and wind live on the Environment entity.");
        m_ui.checkbox("Time of Day", m_renderSettings.timeOfDay);
        m_ui.tooltip("Astronomical sun (declination + hour angle) from Environment > Time / Latitude / Day of Year. Off = the directional light's rotation.");
        m_ui.dragFloat("Time Override (h)", m_renderSettings.timeOverride, 0.02f, -1.0f, 24.0f, "{:.2f}");
        m_ui.tooltip("Start hour for the sun; -1 uses the Environment's time. Any value >= 0 turns time of day on for the scene.");
        m_ui.dragFloat("Day Play Speed", m_renderSettings.daySpeed, 0.05f, 0.0f, 1000.0f, "{:.2f}x");
        m_ui.tooltip("Multiplier on Environment > Day Length (0 = time stands still).");
        m_ui.checkbox("Weather", m_renderSettings.weather);
        m_ui.tooltip("T7.7 weather system: blends clouds, fog, sun intensity and wind across Clear/Cloudy/Overcast/Rain/Storm, soaks porous surfaces, forms puddles and falls GPU rain. Off = authored Environment fields, dry, zero cost (--no-weather).");
        m_ui.checkbox("Weather Demo (60 s)", m_renderSettings.weatherDemo);
        m_ui.tooltip("T7.7 scripted 60 s Clear -> Storm -> Clear weather transition (--weather-demo).");
        m_ui.checkbox("Rain On Camera", m_renderSettings.rainOnCamera);
        m_ui.tooltip("T7.7 optional refracting raindrops beading and sliding on the camera lens while raining (--rain-on-camera). Off by default.");
        m_ui.checkbox("Weather: Flakes", m_renderSettings.weatherFlakes);  // T26.1
        m_ui.tooltip("Snow, ash, dust and embers that a kind of weather (Content/Weather) puts into the air (--no-flakes).");
        m_ui.checkbox("Weather: Lightning", m_renderSettings.lightning);
        m_ui.tooltip("Strikes of lightning: a bolt, light with shadows on everything, clouds that glow, thunder after it (--no-lightning).");
        m_ui.checkbox("Weather: Northern Lights", m_renderSettings.aurora);
        m_ui.tooltip("Northern lights in the night sky of a kind of weather that has them; they light the world a little too (--no-aurora).");
        m_ui.checkbox("Look Zones", m_renderSettings.lookZones);  // T26.2
        m_ui.tooltip("Zones that change the Environment by place, hour and story (--no-look-zones). Off = the values of the Environment everywhere.");
        m_ui.checkbox("Shared Air", m_renderSettings.sharedAir);  // T26.3
        m_ui.tooltip("One wind for everything: gusts travel over grass, trees, cloth, hair and effects; force zones, blasts and fast things push them; bodies part plants (--no-shared-air). Off = each has gusts of its own.");
        m_ui.checkbox("GTAO", m_renderSettings.gtao);
        m_ui.tooltip("Ground-truth ambient occlusion from the visibility depth (meshlet path); occludes indirect light only.");
        m_ui.dragFloat("GTAO Radius", m_renderSettings.gtaoRadius, 0.01f, 0.05f, 8.0f, "{:.2f} m");
        m_ui.sliderFloat("GTAO Intensity", m_renderSettings.gtaoIntensity, 0.1f, 4.0f);
        m_ui.checkbox("GTAO Bent Normals", m_renderSettings.bentNormals);
        m_ui.tooltip("GTAO also outputs the average unoccluded direction: sky/DDGI irradiance is looked up along it and specular occlusion becomes a visibility-cone vs reflection-cone intersection (Jimenez 2016). Off = plain AO (--no-bent-normals).");
        m_ui.checkbox("Camera-Relative Rendering", m_renderSettings.cameraRelative);
        m_ui.tooltip("Positions are kept in double precision and sent to the GPU relative to a point near the camera, so geometry and shadows stay steady far from the world origin (100 km and beyond). Off: absolute float positions, which shake beyond a few km. Same image and cost near the origin.");
        m_ui.checkbox("DirectStorage", m_renderSettings.directStorage);
        m_ui.tooltip("T15.2: textures and cluster pages load through Microsoft DirectStorage: many reads at the same time, unpacked by worker threads. Off (--no-direct-storage): one thread reads one piece after the other. The picture is the same; new detail shows up later.");
        m_ui.checkbox("Compress Packages", m_renderSettings.cookCompress);
        m_ui.tooltip("T15.2: cooking (.achpak) or packaging a game compresses the pak in blocks of 64 KiB. Smaller on disk and less to read. Off (--no-pak-compression): a plain pak, which also works without the DirectStorage DLLs.");
        m_ui.checkbox("Cook Textures Into Pak", m_renderSettings.cookPakTextures);
        m_ui.tooltip("T15.7: cooking (.achpak) or packaging a game stores the cooked textures of all materials, and the game streams them straight from the pak. Off (--no-pak-textures): a small pak whose materials show their plain values.");
        m_ui.checkbox("Cook Cluster Hierarchies", m_renderSettings.cookClusterHierarchies);
        m_ui.tooltip("When cooking (.achpak) or packaging a game, every rigid mesh also stores its cluster hierarchy (.achmesh v2): clusters, groups simplified level by level, errors and bounds, which the packaged game uses for its Cluster LOD (detail follows the screen). About 1 s per million triangles. Off = --no-cluster-hierarchy: the game draws those meshes at full detail.");
        m_ui.checkbox("Spread Shadow Updates", m_renderSettings.shadowTurnSpread);
        m_ui.tooltip("When the sun has moved a little, the shadow maps are drawn again one distance after the other. Off = all in one frame, which is a hitch several times a second when time passes. --no-shadow-spread.");
        m_ui.checkbox("Exact Cloth Shadows", m_renderSettings.shadowClothPieces);
        m_ui.tooltip("Moving cloth redraws only the parts of the shadow maps where it is. Off = everywhere it could swing to: the same picture at a higher cost. --no-cloth-pages.");
        m_ui.checkbox("Plants in the Shadow Cache", m_renderSettings.shadowPlantLayer);
        m_ui.tooltip("Plants that only sway in the wind count as standing still for the static shadow cache. Someone who walks through a wood then no longer draws the wood into the shadow map again. Needs Static Shadow Cache.");
        m_ui.checkbox("Static Shadow Cache", m_renderSettings.shadowStaticCache);
        m_ui.tooltip("Shadow map pages remember the depth of everything that stands still. When something moves, only the movers are drawn again. The shadows are the same; costs 128 MiB of video memory. Off = --no-shadow-cache.");
        m_ui.checkbox("Contact Shadows", m_renderSettings.contactShadows);
        m_ui.tooltip("Screen-space contact shadows: a 16-step depth-buffer march toward the sun (0.2-1 m, half res) and an 8-step march toward the 4 brightest local lights of each cluster cell, min() with the VSM. Crisp shadows under small details the shadow map misses (meshlet path). Off = --no-contact-shadows.");
        bool asyncCompute = m_graph->asyncComputeEnabled();
        if (m_ui.checkbox("Async Compute (fog, aerial)", asyncCompute)) m_graph->setAsyncComputeEnabled(asyncCompute);
        m_ui.tooltip("Runs fog inject/integrate and aerial perspective on the async compute queue, overlapping GTAO, reflections and shading. "
                     "Off: everything on the graphics queue (A/B with the profiler's frame span).");

        m_ui.spacing();
        m_ui.heading("Raytracing & GI (DXR 1.1)");
        const bool rtSupported = m_device->caps().supportsRaytracing();
        m_ui.checkbox("Incremental RT AS", m_renderSettings.incrementalRt);
        m_ui.tooltip("T18.4: compacts static BLASes (PREFER_FAST_TRACE + ALLOW_COMPACTION), skips TLAS when nothing is dirty, updates ring-buffered TLAS on motion (rebuilding on layout/origin/large-motion changes), and builds large instance descriptor lists on GPU. Off: previous behaviour (--no-incremental-rt).");
        m_ui.checkbox(rtSupported ? "DDGI Global Illumination" : "DDGI (no DXR 1.1)", m_renderSettings.ddgi);
        m_ui.tooltip("Dynamic Diffuse Global Illumination via DXR 1.1 RayQuery probe volumes (12x6x12 probes each: octahedral irradiance + Chebyshev visibility).");
        m_ui.sliderFloat("DDGI Intensity", m_renderSettings.ddgiIntensity, 0.0f, 3.0f);
        m_ui.dragFloat("DDGI Probe Spacing", m_renderSettings.ddgiSpacing, 0.05f, 0.75f, 12.0f, "{:.2f}");
        m_ui.checkbox("DDGI Cascades", m_renderSettings.ddgiCascades);
        m_ui.tooltip("Adds 3 nested probe volumes at 3x, 9x and 27x the probe spacing, cross-faded, so bounce light reaches ~370 m (at 2.5 m spacing); far ones update 2x, 4x and 8x less often. Past the last one: sky light occluded by the terrain horizon. Off = --no-ddgi-cascades.");
        m_ui.checkbox("DDGI Probe Relocation", m_renderSettings.ddgiProbeRelocation);
        m_ui.tooltip("Moves probes out of geometry (back-face ratio of 16 fixed rays) and classifies them: active (64 rays), sleeping (nothing within its cells: 32 rays, irradiance only) or off (stuck inside geometry: weight 0, no dark leaks). Off = --no-probe-relocation.");
        m_ui.checkbox("Show DDGI Probes", m_renderSettings.ddgiShowProbes);
        m_ui.tooltip("Probe debug view: green active, blue sleeping, red off (inside geometry, drawn on top), larger circles = coarser cascades; a line joins a relocated probe to its grid point.");
        m_ui.checkbox("Short-Range GI", m_renderSettings.shortRangeGi);
        m_ui.tooltip("Diffuse bounce light and occlusion within a few metres, finer than the probes: half-res screen-space visibility bitmask over last frame's image, one short ray per texel where the screen has no answer, temporal + a-trous denoiser. Needs TAA and the meshlet path. Off = --no-ssgi.");
        m_ui.dragFloat("Short-Range GI Radius", m_renderSettings.shortRangeGiRadius, 0.02f, 0.25f, 10.0f, "{:.2f} m");
        m_ui.tooltip("Surfaces closer than this light each other directly; farther ones come from the DDGI probes.");
        m_ui.checkbox("Short-Range GI Rays", m_renderSettings.shortRangeGiRays);
        m_ui.tooltip("Ray fallback (1 ray per 4 pixels) for what is off screen or hidden. Off = screen-space only, --no-ssgi-rays.");
        m_ui.checkbox("Many Lights (ReSTIR)", m_renderSettings.manyLights);
        m_ui.tooltip("Lights the scene by resampling: every pixel picks one of all nearby lights, reuses the picks of its neighbours and the last frame, and traces its shadow. All lights cast shadows and the cost barely depends on their number. Takes over from clustered lights + local shadow maps at the light count below. Needs DXR 1.1 and the meshlet path. Off = --no-restir.");
        i32 manyLightsFrom = static_cast<i32>(m_renderSettings.manyLightsThreshold);
        if (m_ui.dragInt("Many Lights From", manyLightsFrom, 1.0f, 0, 16384)) m_renderSettings.manyLightsThreshold = static_cast<u32>(manyLightsFrom);
        m_ui.tooltip("Number of point and spot lights in the scene from which ReSTIR takes over. 0 = always (--restir).");
        m_ui.checkbox("Rectangle / Disk Lights", m_renderSettings.areaLights);
        m_ui.tooltip("Rectangle and disk lights keep their shape: highlights take the outline of the light, stretched and blurred by the surface, and shadows soften with distance. Off = they shade like wide spot lights, --no-area-lights.");
        m_ui.checkbox("Emissive Area Lights", m_renderSettings.emissiveLights);
        m_ui.tooltip("While ReSTIR is active, untextured emissive meshes of up to 256 triangles light their surroundings directly, with shadows, instead of only through the GI probes. Off = --no-emissive-lights.");
        m_ui.checkbox(rtSupported ? "RT Specular Reflections" : "RT Reflections (no DXR 1.1)", m_renderSettings.rtReflections);
        m_ui.tooltip("Hardware ray-traced GGX glossy reflections with edge-stopping bilateral denoise.");
        m_ui.sliderFloat("RT Reflection Strength", m_renderSettings.rtReflectionStrength, 0.0f, 1.0f);
        m_ui.checkbox("Hybrid Reflections", m_renderSettings.hybridReflections);
        m_ui.tooltip("Reflections search the screen first and trace a ray only where it has no answer, then a denoiser cleans them up. They follow normal maps, roughness maps and wet spots, up to roughness 0.6. Off = the older ray-only pass, --no-hybrid-reflections.");
        m_ui.checkbox("Screen-Space Reflections", m_renderSettings.screenReflections);
        m_ui.tooltip("The screen search of the hybrid reflections. Off = a ray for every reflecting pixel, --no-screen-reflections.");

        m_ui.spacing();
        m_ui.heading("Shadows");
        m_ui.checkbox("Sun Shadows", m_renderSettings.shadows);
        static const std::vector<std::string> techniques{ "Cascaded (CSM)", "Virtual Shadow Maps" };
        i32 tech = static_cast<i32>(m_renderSettings.shadowTechnique);
        if (m_ui.combo("Technique", tech, techniques)) m_renderSettings.shadowTechnique = static_cast<render::ShadowTechnique>(tech);
        m_ui.tooltip("Virtual shadow maps: 10-level clipmap of 16k pages, cached; only changed pages are re-rendered (needs mesh shaders).");
        static const std::vector<std::string> res{ "1024", "2048", "4096" };
        i32 ri = m_renderSettings.cascadeResolution >= 4096 ? 2 : (m_renderSettings.cascadeResolution >= 2048 ? 1 : 0);
        if (m_ui.combo("Cascade Resolution", ri, res)) m_renderSettings.cascadeResolution = 1024u << ri;
        i32 cascades = static_cast<i32>(m_renderSettings.cascadeCount);
        if (m_ui.dragInt("Cascades", cascades, 0.05f, 1, 4)) m_renderSettings.cascadeCount = static_cast<u32>(cascades);
        m_ui.checkbox("Cascade Shadow Cache", m_renderSettings.cascadeCache);
        m_ui.tooltip("T17.3: caches static casters per CSM cascade (texel-snapped, at most one far cascade scrolls per frame), composes movers over dirty rects, and drops sub-texel casters. Off = --no-cascade-cache.");

        m_ui.spacing();
        m_ui.heading("Texture Streaming");
        content::StreamingSettings& ss = m_assets->streamer().settings();
        m_ui.checkbox("Feedback Streaming", ss.streaming);
        m_ui.tooltip("On: each texture keeps the mips visible pixels need. Off: every texture wants full detail (budget permitting).");
        m_ui.checkbox("Large Terrain", m_renderSettings.largeTerrain);
        m_ui.tooltip("T11.1: streamed terrain of up to 16 km. Off: Large Terrain components are not drawn (--no-large-terrain).");
        m_ui.checkbox("Biomes", m_renderSettings.biomes);
        m_ui.tooltip("T11.3: Biome Species entities cover the large terrain by rules (ground, slope, height, moisture, groups). The GPU places them tile by tile around the camera; far ones are impostors. Off: nothing is placed (--no-biomes).");
        m_ui.checkbox("Fur", m_renderSettings.fur);
        m_ui.tooltip("T13.3: a Fur component grows hair strands on the mesh of its entity. Compute shaders draw each one as a line; far away fewer, wider ones stand for the rest. They shade each other and scatter light as hair does. Off: bare skin (--no-fur).");
        m_ui.checkbox("Fur Simulation", m_renderSettings.furSimulation);
        m_ui.tooltip("T13.4: one strand of every 64 is simulated on the GPU: it lags behind the body, swings back, blows in the wind and slides off the limbs. The others bend with the ones near them. Off: strands stand still on the skin (--no-fur-sim).");
        m_ui.checkbox("Fur Coats", m_renderSettings.furCoat);
        m_ui.tooltip("T13.8: the nearest characters have strands of fur. The others wear a coat: their skin is lifted by the height of the fur and lit as hair. Strands thin out into it with the distance. Rays see the coat on everyone. Off: characters without strands are bare (--no-fur-coat, --fur-strands N).");
        m_ui.checkbox("Cloth", m_renderSettings.cloth);
        m_ui.tooltip("T13.5/T23.2: a Cloth component lets the mesh of its entity hang, fold and blow in the wind. The GPU simulates its points in small steps and keeps them off the bodies nearby. Off: cloth keeps the shape of its pose (--no-cloth).");
        if (m_renderSettings.cloth)
        {
            i32 maxCloths = static_cast<i32>(m_renderSettings.maxActiveCloths);
            if (m_ui.dragInt("Max Active Cloths", maxCloths, 0.1f, 1, 32)) m_renderSettings.maxActiveCloths = static_cast<u32>(maxCloths);
            m_ui.tooltip("T23.2: nearest cloths simulated on GPU; excess fall back smoothly to Dynamic Bones or plain animation.");
        }
        bool dynBonesOn = anim::dynamicBonesEnabled();
        if (m_ui.checkbox("Dynamic Bones", dynBonesOn)) anim::setDynamicBonesEnabled(dynBonesOn);
        m_ui.tooltip("T23.1: simulates bone chains in Dynamic Bones components (garments, tails, hair, straps) after the animation using CPU XPBD substeps with body capsules and ground collision. Off: exact animated pose bit for bit (--no-dynamic-bones).");
        bool ragdollsOn = anim::ragdollsEnabled();
        if (m_ui.checkbox("Ragdolls", ragdollsOn)) anim::setRagdollsEnabled(ragdollsOn);
        m_ui.tooltip("T23.4: characters with a Ragdoll component give way to blows, fall as things fall and stand up again. Costs nothing while nobody is struck or down. Off: they keep their animation (--no-ragdoll).");
        bool placedOn = anim::bodyPlacementEnabled();  // T26.4
        if (m_ui.checkbox("Feet And Aim", placedOn)) anim::setBodyPlacementEnabled(placedOn);
        m_ui.tooltip("Feet On The Ground and Aim: feet find stairs and slopes, spines turn to their target (--no-body-placement). Off = poses as the clips made them.");
        bool matchOn = anim::motionMatchingEnabled();  // T26.11
        if (m_ui.checkbox("Motion Matching", matchOn)) anim::setMotionMatchingEnabled(matchOn);
        m_ui.tooltip("Match states of animation graphs look for the moment in their clips that fits pose and path best (--no-motion-matching). Off = they play the going clip with the nearest speed and the controller moves the character.");
        (void)m_ui.checkbox("Vibration", m_vibrates);  // T26.13
        m_ui.tooltip("Gamepads tremble in play mode, from effects, scripts (vibrate) and shaking cameras (--no-vibration). A player also has a slider for it in the menu.");
        (void)m_ui.checkbox("Loudness Window", m_audio.window);
        m_ui.tooltip("Loud sounds push the quiet ones down, as the mixer says: Sound tab, Mixer (--no-loudness-window). Off = the limiter alone holds the peaks.");
        anim::CrowdSettings& crowdOf = anim::crowdSettings();  // T26.12
        (void)m_ui.checkbox("Crowd Animation", crowdOf.enabled);
        m_ui.tooltip("Characters get new poses as often as one can see it, blended in between; those a few pixels tall share poses (--no-crowd-lod). Off = everybody gets a pose every frame.");
        if (crowdOf.enabled)
        {
            f32 poses = static_cast<f32>(crowdOf.poses);
            if (m_ui.dragFloat("New Poses A Frame", poses, 1.0f, 8.0f, 5000.0f)) crowdOf.poses = static_cast<u32>(poses);
            m_ui.tooltip("The most there may be, the player's and those near by not counted out. More due: all others wait longer.");
        }
        bool facesOn = anim::facesEnabled();  // T26.7
        if (m_ui.checkbox("Faces", facesOn)) anim::setFacesEnabled(facesOn);
        m_ui.tooltip("The Face component: mouths follow voices, eyes blink, glance and look at who speaks, moods show (--no-faces). Off = faces as the clips made them.");
        bool inertialOn = anim::inertialBlendingEnabled();
        if (m_ui.checkbox("Inertial Blending", inertialOn)) anim::setInertialBlendingEnabled(inertialOn);
        m_ui.tooltip("T22.1: uses Bollo (GDC 2018) quintic inertialization on animation state transitions so pose position and velocity stay continuous without evaluating both states. Off: classic cross-fading (--no-inertial-blend).");
        m_ui.checkbox("Character LODs", m_renderSettings.characterLod);
        m_ui.tooltip("T13.7: skinned meshes get levels of detail and only the vertices of their level are skinned. Rays meet a coarse level whose hierarchy is moved instead of rebuilt, and only the shadow pages around moving limbs are drawn again. Off: full detail everywhere, rebuilt every frame.");
        m_ui.checkbox("Morph Targets", m_renderSettings.morphs);
        m_ui.tooltip("T13.6: shapes a mesh can blend to (smile, blink, ...), weighted by clips, the Morph Targets component and scripts (setMorph). The GPU adds them before the skinning. Off: every mesh keeps its rest shape (--no-morphs).");
        m_ui.checkbox("Grass", m_renderSettings.grass);
        m_ui.tooltip("T11.4: a Grass entity covers the large terrain's grass layer with blades made in mesh shaders. They sway in the wind and bend under characters, moving bodies and Grass Pushers. Off: no blades (--no-grass).");
        m_ui.checkbox("Tree Wind", m_renderSettings.treeWind);
        m_ui.tooltip("T11.5: generated trees bend at the trunk, swing their branches and flutter their leaves in gusts that follow the cloud wind. Off: they stand still (--no-tree-wind).");
        m_ui.checkbox("Snow and Mud Deformation", m_renderSettings.groundDeform);
        m_ui.tooltip("T11.6: near the camera snow and mud lie on the large terrain with real depth. Feet, moving bodies and Grass Pushers leave prints and trails, which fill up again with time and snowfall. Off: flat ground (--no-ground-deform).");
        m_ui.checkbox("Terrain Virtual Texture", m_renderSettings.terrainVt);
        m_ui.tooltip("T11.2: the large terrain's 16 ground layers, roads and still decals are blended once into 128-texel pages where the camera looks, and shading reads the result. Off: the procedural ground without roads (--no-terrain-vt).");
        m_ui.checkbox("Terrain Holes", m_renderSettings.terrainHoles);
        m_ui.tooltip("T26.10: entrances to caves and cellars, made with the brush modes Hole and Fill Hole of a Large Terrain. Off: the picture shows closed ground there; one still falls through (--no-terrain-holes).");
        m_ui.checkbox("Ground Textures", m_renderSettings.groundTextures);
        m_ui.tooltip("T16.8: an entity with Ground Textures puts scanned materials on the layers of the large terrain. They are mixed into the virtual texture, so shading costs the same. Off = the computed layers.");
        m_ui.checkbox("Terrain Anti-Tiling", m_renderSettings.terrainAntiTiling);
        m_ui.tooltip("T19.3: the small terrain's splat and the large terrain's baked layers are read through a hexagon grid (three taps, each hexagon offset and turned at random, histogram-preserving), so a repeating layer shows no tile grid. Off: the previous read of the layers and the splat (--no-antitiling).");
        m_ui.checkbox("Texture Tiles", m_renderSettings.textureTiles);
        m_ui.tooltip("T10.7: textures of 8192 texels and more load only the 64 KiB tiles that visible pixels need, so a 16384 x 16384 terrain texture fits in a few dozen MiB. Off = --no-texture-tiles: they stream whole mips like all others.");
        i32 budget = static_cast<i32>(ss.budgetMB);
        if (m_ui.dragInt("Pool Budget (MiB)", budget, 4.0f, 64, 16384)) ss.budgetMB = static_cast<u32>(budget);
        m_ui.dragInt("Mip Bias", ss.mipBias, 0.05f, -2, 4);
        i32 keep = static_cast<i32>(ss.keepFrames);
        if (m_ui.dragInt("Keep Frames", keep, 1.0f, 1, 2000)) ss.keepFrames = static_cast<u32>(keep);
        {
            const content::StreamingStats& ts = m_assets->streamer().stats();
            constexpr f64 kMiB = 1.0 / (1024.0 * 1024.0);
            m_ui.textf("Textures         {} ({} streamed)", ts.textures, ts.streamed);
            m_ui.textf("Resident         {:.0f} / {:.0f} MiB", ts.residentBytes * kMiB, ts.budgetBytes * kMiB);
            m_ui.textf("Wanted / full    {:.0f} / {:.0f} MiB", ts.wantedBytes * kMiB, ts.fullBytes * kMiB);
            m_ui.textf("Tile pool        {:.0f} MiB", ts.poolBytes * kMiB);
            m_ui.textf("IO / uploads     {} / {}", ts.ioInFlight, ts.uploadsInFlight);
            m_ui.textf("Mips in / out    {} / {}", ts.mipsLoaded, ts.mipsEvicted);
            if (ts.tiledTextures > 0)
            {
                m_ui.textf("Tiles            {} / {} ({} textures)", ts.tilesResident, ts.tiles, ts.tiledTextures);
                m_ui.textf("Tiles in / out   {} / {}", ts.tilesLoaded, ts.tilesEvicted);
            }
            if (ts.budgetLimited > 0) m_ui.textf("Over budget      {} waiting", ts.budgetLimited);
        }

        m_ui.spacing();
        drawStreamStats();  // T25.4

        m_ui.spacing();
        m_ui.heading("Frame");
        const render::WorldRenderStats& rs = m_renderer->stats();
        m_ui.textf("Instances        {}", rs.instances);
        m_ui.textf("Shadow casters   {}", rs.shadowCasters);
        m_ui.textf("Local lights     {}", rs.localLights);
        m_ui.textf("Sun              {}", rs.hasSun ? "yes" : "no");
        m_ui.textf("Viewport         {} x {} ({}x)", m_viewports[0].width, m_viewports[0].height, viewportCount());
        m_ui.textf("Render res       {} x {}", rs.renderWidth, rs.renderHeight);
        m_ui.textf("Light clusters   {}", rs.clusters);
        m_ui.textf("Geometry path    {}", rs.meshletPath ? "meshlet visibility buffer" : "forward (vertex shaders)");
        m_ui.textf("Meshlets         {} drawn of {}", rs.meshletsDrawn, rs.meshlets);
        m_ui.textf("  phase 1 / 2    {} / {}", rs.meshletsPhase1, rs.meshletsPhase2);
        if (rs.materialBinning) m_ui.textf("Material bins    {} ({} textured, {} extended)", rs.materialBins, rs.texturedBins, rs.shadingModelBins);
        m_ui.textf("Extended BRDF    {}", rs.extendedBrdf ? "on" : "off");
        m_ui.textf("Screen-Space SSS {}", rs.subsurfaceScattering ? "active" : (m_renderSettings.subsurfaceScattering ? "standby" : "off"));
        m_ui.textf("LOD instances    {} {} {} {} {} {} {} {}", rs.lodInstances[0], rs.lodInstances[1], rs.lodInstances[2], rs.lodInstances[3],
            rs.lodInstances[4], rs.lodInstances[5], rs.lodInstances[6], rs.lodInstances[7]);
        if (rs.vsmActive)
        {
            m_ui.textf("VSM pages        {} resident / {}", rs.vsmPagesResident, rs.vsmPoolPages);
            m_ui.textf("  rendered       {} pages, {} draws", rs.vsmPagesRendered, rs.vsmCommands);
            if (m_renderSettings.shadowStaticCache) m_ui.textf("  static layer   {} reused, {} built", rs.vsmPagesReused, rs.vsmPagesBuilt);
            m_ui.textf("  local lights   {} with shadow slots", rs.vsmLocalLights);
        }
        else
        {
            if (rs.cascades > 0 && rs.cascadeCacheActive)
                m_ui.textf("Shadows          cascaded ({} cached, {} rebuilt)", rs.cascadesCached, rs.cascadesRebuilt);
            else
                m_ui.textf("Shadows          {}", rs.cascades > 0 ? "cascaded" : "off");
        }
        m_ui.textf("Bloom levels     {}", rs.bloomLevels);
        m_ui.textf("Motion blur      {} ({:.0f} deg, cam {:.2f}x / obj {:.2f}x)", rs.motionBlurActive ? "on" : "off",
            m_renderSettings.motionBlurShutterAngle, m_renderSettings.motionBlurCameraScale, m_renderSettings.motionBlurObjectScale);
        m_ui.textf("Depth of field   {} (focus {:.2f} m, f/{:.1f}, {:.0f} mm{})", rs.dofActive ? "on" : "off",
            rs.dofFocusDistance, rs.dofFStop, rs.dofFocalLengthMm, rs.dofCinematic ? ", cinematic" : "");
        m_ui.textf("Color pipeline   {} (LUT {}, {}, {}{})", m_renderSettings.colorGrading ? "on" : "off",
            rs.colorGradingActive ? "active" : "bypass", rs.filmicTonemap ? "Filmic" : "ACES",
            rs.physicalExposureActive ? std::format("EV100 {:.1f}", rs.physicalEv100) : (m_renderSettings.autoExposure ? "auto exp" : "manual exp"),
            rs.lensEffectsActive ? ", lens on" : "");
        {
            const auto& ds = m_drs.stats();
            m_ui.textf("Upscaler / DRS   {} ({:.0f}%{}) | DRS {}",
                !m_renderSettings.taa ? "off" : (rs.enhancedUpscaler ? "T14.7" : "legacy"),
                rs.activeRenderScale * 100.0f, rs.reactiveMaskActive ? "+reactive" : "",
                ds.active ? std::format("on {:.1f} ms (span {:.2f} ms, adj {})", ds.targetMs, ds.filteredSpanMs, ds.adjustments) : std::string("off"));
        }
        if (rs.rtSupported)
        {
            m_ui.textf("DXR 1.1          {} BLAS, {} TLAS inst", rs.rtBlasCount, rs.rtInstances);
            m_ui.textf("DDGI / RT Refl   {} ({}/{} probes) / {}", rs.ddgiActive ? "on" : "off", rs.ddgiProbesUpdated, rs.ddgiProbes, rs.rtReflectionsActive ? "on" : "off");
            if (rs.ddgiActive)
                m_ui.textf("DDGI cascades    {} (reach {:.0f} m), terrain sky visibility {}", rs.ddgiCascades, 5.5f * rs.ddgiCascadeSpacing[(std::max)(rs.ddgiCascades, 1u) - 1], rs.terrainSkyVisibility ? "on" : "off");
            if (rs.ddgiRelocationActive)
                m_ui.textf("DDGI probes      {} active / {} sleeping / {} off / {} moved, {} of {} rays", rs.ddgiProbesActive, rs.ddgiProbesSleeping,
                           rs.ddgiProbesOff, rs.ddgiProbesRelocated, rs.ddgiRaysPerFrame, rs.ddgiRaysPerFrameFull);
        }
        m_ui.textf("Atmosphere       sky {} / aerial {} / fog {} ({}x{}x{}) / GTAO {} / contact sh {}", rs.physicalSky ? "on" : "off", rs.aerialPerspective ? "on" : "off",
                   rs.volumetricFog ? "on" : "off", rs.fogFroxels[0], rs.fogFroxels[1], rs.fogFroxels[2], rs.gtaoActive ? (rs.bentNormalsActive ? "on+bent" : "on") : "off",
                   rs.contactShadowsActive ? "on" : "off");
        m_ui.textf("Short-range GI   {} (radius {:.1f} m, rays {})", rs.shortRangeGiActive ? "on" : "off", m_renderSettings.shortRangeGiRadius, rs.shortRangeGiRaysActive ? "on" : "off");
        m_ui.textf("Many lights      {} ({} lights, {} of them area, {} emissive triangles)", rs.manyLightsActive ? "ReSTIR" : "clustered", rs.localLights, rs.areaLights, rs.emissiveTriangles);
        if (const mind::MindStats& ai = m_minds.stats(); ai.senses + ai.minds > 0)
            m_ui.textf("AI               {:.2f} ms ({} with senses, {} minds, {} rays, {} thoughts)", ai.milliseconds, ai.senses, ai.minds, ai.rays, ai.thoughts);
        if (const story::StoryStats& told = m_game->story().stats(); m_playing && told.quests + told.lines + told.cutscenes > 0)
            m_ui.textf("Stories          {:.3f} ms ({} quests, {} under way, {} conditions)", told.milliseconds, told.quests, told.active, told.conditions);
        if (const NavStats& nav = m_navigation.stats(); nav.agents > 0)
            m_ui.textf("Navigation       {:.2f} ms ({} agents, {} tiles, {} polygons)", nav.lastUpdateMs, nav.agents, nav.tiles, nav.polys);
        if (const anim::RagdollStats& doll = anim::lastRagdollStats(); doll.struck + doll.falling + doll.resting + doll.rising > 0)
            m_ui.textf("Ragdolls         {:.2f} ms ({} struck, {} falling, {} at rest, {} standing up)", doll.lastCpuMs, doll.struck, doll.falling, doll.resting, doll.rising);
        m_ui.textf("Clouds           {} (trace {}x{}, half res + temporal)", rs.volumetricClouds ? "on" : "off", rs.cloudDims[0], rs.cloudDims[1]);
        m_ui.textf("Cloud queue      {} (geometry {:.0f}%)", rs.cloudsAsync ? "async" : "graphics", rs.geometryCoverage * 100.0f);
        m_ui.textf("Cirrus           {}", rs.cirrus ? "on" : "off");
        m_ui.textf("Far cloud shadow {}", rs.cloudShadowFar ? "on" : "off");
        m_ui.textf("Terrain shadow   {}", rs.terrainHorizonShadow ? "on" : "off");
        if (rs.timeOfDayHours >= 0.0f) m_ui.textf("Time of day      {:.2f} h", rs.timeOfDayHours);
        if (rs.fogVolumes > 0u) m_ui.textf("Fog volumes      {}", rs.fogVolumes);
        else m_ui.textf("Time of day      off");
        if (rs.terrainChunks > 0 || rs.foliageInstances > 0 || rs.particleEmitters > 0)
        {
            m_ui.textf("World            {} terrain chunks, {} foliage, {} emitters", rs.terrainChunks, rs.foliageInstances, rs.particleEmitters);
            if (rs.particleEmitters > 0)
            {
                m_ui.textf("Particles        lit {} | fog coupling {} | features {}",
                    rs.litParticlesActive ? "on" : "off",
                    rs.particleFogActive ? "on" : "off",
                    rs.particleFeaturesActive ? "on" : "off");
                if (rs.particleFeaturesActive)
                    m_ui.textf("Particle T14.2   {} ribbons, {} mesh, {} light slots",
                        rs.particleRibbons, rs.particleMeshEmitters, rs.particleLightSlots);
            }
            if (rs.weatherActive)
                m_ui.textf("Weather (T7.7)   state {:.2f} | wetness {:.2f} | rain {:.2f} | {} drops | occl {}",
                    rs.weatherStateValue, rs.weatherWetness, rs.weatherRain, rs.rainDropCount, rs.rainOcclusionActive ? "on" : "off");
            if (const world::WeatherNow& wn = m_scene.weatherNow(); wn.active && wn.kind != 0)
                m_ui.textf("Weather kind     {} {:.0f}% | {} flakes | snow {:.2f} | dust {:.2f} | {} strikes", m_assets->nameOf(wn.kind), wn.share * 100.0f, rs.weatherFlakes, rs.weatherSnow, rs.weatherDust, rs.weatherStrikes);
        }
        m_ui.spacing();
        m_ui.textDim("Environment, fog and exposure live on the");
        m_ui.textDim("Environment entity (see the Outliner).");
        m_ui.endPanel();
    }

    // =================================================================================
    // Bottom dock: content browser / console / profiler
    // =================================================================================
    void EditorApp::drawContentBrowser(const Rect& r)
    {
        const ui::Style& st = m_ui.style();
        m_ui.beginPanel("BottomDock", r, false, st.panelBg);
        static const std::vector<std::string> tabs{ "Content Browser|Content", "Console", "Profiler|Perf", "Material Graph|Mat", "Logic Graph|Logic", "Game", "Animation|Anim", "Animation Graph|A.Graph", "Interface|UI", "Story", "Effect", "Sound", "Sprites", "Languages|Lang" };
        m_ui.tabBar("##bottomTabs", tabs, m_bottomTab);
        if (m_bottomTab == 1) { drawConsole(r); m_ui.endPanel(); return; }
        if (m_bottomTab == 2) { drawProfiler(r); m_ui.endPanel(); return; }
        if (m_bottomTab == 3) { drawMaterialGraphPanel(r); m_ui.endPanel(); return; }
        if (m_bottomTab == kGraphTab) { drawLogicGraphPanel(r); m_ui.endPanel(); return; }
        if (m_bottomTab == kGameTab) { drawGamePanel(r); m_ui.endPanel(); return; }  // T21.7
        if (m_bottomTab == kClipTab) { drawClipPanel(r); m_ui.endPanel(); return; }  // T22.2
        if (m_bottomTab == kAnimGraphTab) { drawAnimGraphPanel(r); m_ui.endPanel(); return; }  // T22.4
        if (m_bottomTab == kInterfaceTab) { drawInterfacePanel(r); m_ui.endPanel(); return; }  // T24.4
        if (m_bottomTab == kStoryTab) { drawStoryPanel(r); m_ui.endPanel(); return; }  // T24.3
        if (m_bottomTab == kEffectTab) { drawEffectPanel(r); m_ui.endPanel(); return; }  // T25.5
        if (m_bottomTab == kLanguageTab) { drawLanguagePanel(r); m_ui.endPanel(); return; }  // T25.10
        if (m_bottomTab == kSpriteTab) { drawSpritePanel(r); m_ui.endPanel(); return; }  // T25.7
        if (m_bottomTab == kSoundTab) { drawSoundPanel(r); m_ui.endPanel(); return; }  // T25.6

        static const std::vector<std::string> filters{ "All", "Meshes", "Materials", "Textures", "Audio", "Scripts", "Prefabs", "MatGraphs", "Classes", "Animations", "Effects" };
        const f32 filterW = 110.0f * st.scale;
        // toolbar row: filter | search | buttons
        {
            const Rect row = m_ui.allocate(m_ui.availableWidth(), m_ui.frameHeight());
            m_ui.beginPanel("##cbFilter", { row.x - st.padding, row.y - st.padding, filterW + st.padding * 2, row.h + st.padding * 2 }, false, 0);
            m_ui.combo("##filter", m_contentFilter, filters);
            m_ui.endPanel();
            const f32 btnW = 116.0f * st.scale;
            const Rect search{ row.x + filterW + 6, row.y, (std::max)(80.0f, row.w - filterW - btnW * 5 - 48), row.h };
            m_ui.beginPanel("##cbSearch", { search.x - st.padding, search.y - st.padding, search.w + st.padding * 2, search.h + st.padding * 2 }, false, 0);
            m_ui.searchText("##search", m_contentSearch, true);
            if (m_contentSearch.empty())
            {
                const Rect fr = m_ui.lastItem().rect;
                m_ui.drawText(m_ui.draw(), { fr.x + st.framePadding * 2, fr.y + st.framePadding }, "Search assets...", st.textDim);
            }
            m_ui.endPanel();
            m_ui.beginPanel("##cbButtons", { search.right() + 6 - st.padding, row.y - st.padding, btnW * 5 + 42 + st.padding * 2, row.h + st.padding * 2 }, false, 0);
            if (m_ui.button("New Material", { btnW, 0 }))
            {
                beginEdit("New Material");
                m_selectedAsset = m_assets->createMaterial("Material");
                m_selected = ecs::kNullEntity;
            }
            m_ui.sameLine(6);
            if (m_ui.button("New Anim Graph", { btnW, 0 }))
            {
                m_selectedAsset = createNewAnimGraph("NewAnimGraph");
                m_selected = ecs::kNullEntity;
            }
            m_ui.sameLine(6);
            if (m_ui.button("New Interface", { btnW, 0 })) createInterfaceAsset(false);  // T24.4
            m_ui.sameLine(6);
            if (m_ui.button("New Style", { btnW, 0 })) createInterfaceAsset(true);
            m_ui.sameLine(6);
            if (m_ui.button("Import glTF...", { btnW, 0 }))
            {
                if (auto p = m_window->openFileDialog(kGltfFilter)) importGltf(*p);
            }
            m_ui.endPanel();
        }

        if (m_contentFilter == kClassFilter) { drawClassTree(); m_ui.endPanel(); return; }  // T21.2

        struct Entry { u64 id; reflect::AssetKind kind; };
        std::vector<Entry> entries;
        auto addAll = [&](const std::vector<u64>& ids, reflect::AssetKind kind) {
            for (u64 id : ids)
            {
                if (const auto* m = kind == reflect::AssetKind::Mesh ? m_assets->mesh(id) : nullptr; m && (m->rayOnly || m->path.starts_with("generated://building/"))) continue;
                if (containsNoCase(m_assets->nameOf(id), m_contentSearch)) entries.push_back({ id, kind });
            }
        };
        if (m_contentFilter == 0 || m_contentFilter == 1) addAll(m_assets->meshes(), reflect::AssetKind::Mesh);
        if (m_contentFilter == 0 || m_contentFilter == 2) addAll(m_assets->materials(), reflect::AssetKind::Material);
        if (m_contentFilter == 0 || m_contentFilter == 3) addAll(m_assets->textures(), reflect::AssetKind::Texture);
        if (m_contentFilter == 0 || m_contentFilter == 4) addAll(m_assets->audioClips(), reflect::AssetKind::Audio);
        if (m_contentFilter == 0 || m_contentFilter == 4) addAll(m_assets->sounds(), reflect::AssetKind::Sound);  // T25.6
        if (m_contentFilter == 0 || m_contentFilter == 3) addAll(m_assets->sprites(), reflect::AssetKind::Sprite);  // T25.7
        if (m_contentFilter == 0 || m_contentFilter == 5) addAll(m_assets->scripts(), reflect::AssetKind::Script);
        if (m_contentFilter == 0 || m_contentFilter == 6) addAll(m_assets->prefabs(), reflect::AssetKind::Prefab);
        if (m_contentFilter == 0 || m_contentFilter == 7) addAll(m_assets->materialGraphs(), reflect::AssetKind::MaterialGraph);
        if (m_contentFilter == 0) addAll(m_assets->entityClasses(), reflect::AssetKind::Class);
        if (m_contentFilter == 0 || m_contentFilter == 9) addAll(m_assets->animClips(), reflect::AssetKind::AnimClip);
        if (m_contentFilter == 0 || m_contentFilter == 9) addAll(m_assets->animGraphs(), reflect::AssetKind::AnimGraph);
        if (m_contentFilter == 0 || m_contentFilter == 10) addAll(m_assets->effects(), reflect::AssetKind::Effect);
        if (m_contentFilter == 0 || m_contentFilter == 10) addAll(m_assets->weathers(), reflect::AssetKind::Weather);  // T26.1

        m_ui.beginChild("##assets", { 0, 0 }, false);
        const f32 tile = 86.0f * st.scale;
        const f32 gap = 6.0f * st.scale;
        const f32 textH = m_font.lineHeight() + 4;
        const i32 perRow = (std::max)(1, static_cast<i32>((m_ui.availableWidth() + gap) / (tile + gap)));
        const platform::InputState& in = m_window->input();
        for (usize i = 0; i < entries.size(); ++i)
        {
            const Entry& en = entries[i];
            if (i % perRow != 0) m_ui.sameLine(gap);
            const Rect t = m_ui.allocate(tile, tile + textH);
            const bool hovered = m_ui.isHovering(t);
            const bool selected = (en.id == m_selectedAsset);
            ui::DrawList& dl = m_ui.draw();
            dl.rectFilled(t, selected ? st.selection : (hovered ? st.selectionHover : st.frameBg));
            const Rect thumb{ t.x + 6, t.y + 6, tile - 12, tile - 12 };
            switch (en.kind)
            {
                case reflect::AssetKind::Texture:
                    if (const content::TextureAsset* tx = m_assets->texture(en.id)) dl.image(thumb, tx->srv | (tx->srgb ? ui::kColorPicture : 0u));
                    break;
                case reflect::AssetKind::Sprite:  // T25.7: its first frame
                    if (const content::SpriteAsset* a = m_assets->sprite(en.id))
                    {
                        Vec2 a0, a1;
                        if (const u32 srv = spritePicture(*a, 0, a0, a1))
                        {
                            const f32 fw = static_cast<f32>(a->sheet->frameWidth), fh = static_cast<f32>(a->sheet->frameHeight), k = (std::min)(thumb.w / fw, thumb.h / fh);
                            dl.image({ thumb.x + (thumb.w - fw * k) * 0.5f, thumb.y + (thumb.h - fh * k) * 0.5f, fw * k, fh * k }, srv, a0, a1);
                        }
                    }
                    break;
                case reflect::AssetKind::Weather: drawWeatherIcon(en.id, thumb); break;  // T26.1
                case reflect::AssetKind::Material:
                    if (const content::MaterialAsset* m = m_assets->material(en.id))
                    {
                        const Vec3 lit = m->baseColor * (1.0f - m->metallic * 0.3f) + m->emissive * m->emissiveIntensity * 0.15f;
                        dl.circleFilled({ thumb.x + thumb.w * 0.5f, thumb.y + thumb.h * 0.5f }, thumb.w * 0.42f, toDisplay(lit * 0.45f), 32);
                        dl.circleFilled({ thumb.x + thumb.w * 0.46f, thumb.y + thumb.h * 0.46f }, thumb.w * 0.36f, toDisplay(lit), 32);
                        const f32 spec = (1.0f - m->roughness) * 0.9f;
                        dl.circleFilled({ thumb.x + thumb.w * 0.36f, thumb.y + thumb.h * 0.34f }, thumb.w * (0.05f + 0.08f * m->roughness),
                            rgba(255, 255, 255, static_cast<u32>(spec * 220)), 16);
                    }
                    break;
                default:
                    dl.rectFilled(thumb, st.button);
                    m_ui.icon(ui::Icon::Cube, thumb.shrink(thumb.w * 0.22f), st.text);
                    break;
            }
            const std::string name = m_assets->nameOf(en.id);
            m_ui.mark(name, t);  // a --ui script can double-click it by name
            dl.pushClip({ t.x + 2, t.bottom() - textH, t.w - 4, textH });
            const f32 nw = m_ui.textWidth(name);
            m_ui.drawText(dl, { t.x + (std::max)(3.0f, (t.w - nw) * 0.5f), t.bottom() - textH + 1 }, name, st.text);
            dl.popClip();
            const bool interfaceAsset = en.kind == reflect::AssetKind::Script && m_assets->script(en.id) &&
                                        (achui::isInterfacePath(m_assets->script(en.id)->path) || achui::isStylePath(m_assets->script(en.id)->path));  // T24.4
            const bool storyAsset = en.kind == reflect::AssetKind::Script && m_assets->script(en.id) && story::isStoryPath(m_assets->script(en.id)->path);  // T24.3
            const char* kindName = storyAsset ? (m_assets->script(en.id)->path.ends_with(story::kQuestExtension) ? "Quest" : "Cutscene") : interfaceAsset ? (achui::isStylePath(m_assets->script(en.id)->path) ? "Style" : "Interface")
                                 : en.kind == reflect::AssetKind::Mesh ? "Mesh"
                                 : (en.kind == reflect::AssetKind::Material ? "Material"
                                 : (en.kind == reflect::AssetKind::Texture ? "Texture"
                                 : (en.kind == reflect::AssetKind::Audio ? "Audio"
                                 : (en.kind == reflect::AssetKind::Script ? "Script"
                                 : (en.kind == reflect::AssetKind::Prefab ? "Prefab"
                                 : (en.kind == reflect::AssetKind::Class ? "Class"
                                 : (en.kind == reflect::AssetKind::AnimClip ? "AnimClip"
                                 : (en.kind == reflect::AssetKind::AnimGraph ? "AnimGraph"
                                 : (en.kind == reflect::AssetKind::Effect ? "Effect" : en.kind == reflect::AssetKind::Sound ? "Sound" : en.kind == reflect::AssetKind::Sprite ? "Sprites" : en.kind == reflect::AssetKind::Weather ? "Weather" : "MatGraph")))))))));
            if (hovered)
            {
                if (in.mousePressed[0])
                {
                    m_selectedAsset = en.id;
                    m_selected = ecs::kNullEntity;
                    m_dragAsset = (en.kind == reflect::AssetKind::Texture) ? 0 : en.id;
                }
                if (in.mouseDoubleClicked[0] && en.kind == reflect::AssetKind::Mesh)
                {
                    beginEdit("Spawn");
                    const EntityId e = createPrimitive(name, en.id, 0);
                    m_scene.transform(e).position = m_viewports[0].camera.position + m_viewports[0].camera.forward() * 6.0f;
                    m_scene.updateTransforms();
                    select(e);
                }
                else if (in.mouseDoubleClicked[0] && en.kind == reflect::AssetKind::Prefab)
                {
                    beginEdit("Instantiate Prefab");
                    const DVec3 pos = m_viewports[0].camera.position + m_viewports[0].camera.forward() * 6.0f;
                    select(world::instantiatePrefab(m_scene, *m_assets, en.id, pos));
                }
                else if (in.mouseDoubleClicked[0] && en.kind == reflect::AssetKind::Class) m_openClassNext = en.id;
                else if (in.mouseDoubleClicked[0] && en.kind == reflect::AssetKind::AnimClip) { if (m_scene.isValid(m_clip.entity)) select(m_clip.entity); m_bottomTab = kClipTab; editClip(en.id); }  // T22.2
                else if (in.mouseDoubleClicked[0] && en.kind == reflect::AssetKind::Script && m_assets->script(en.id)->path.ends_with(script::kGraphExtension)) openGraph(m_assets->script(en.id)->path);
                else if (in.mouseDoubleClicked[0] && en.kind == reflect::AssetKind::AnimGraph) openAnimGraph(m_assets->pathOf(en.id));
                else if (in.mouseDoubleClicked[0] && en.kind == reflect::AssetKind::Script &&
                         (achui::isInterfacePath(m_assets->script(en.id)->path) || achui::isStylePath(m_assets->script(en.id)->path))) openInterface(en.id);  // T24.4
                else if (in.mouseDoubleClicked[0] && storyAsset) openStory(en.id);
                else if (in.mouseDoubleClicked[0] && en.kind == reflect::AssetKind::Effect) openEffect(en.id);  // T25.5
                else if (in.mouseDoubleClicked[0] && en.kind == reflect::AssetKind::Weather) useWeather(en.id);  // T26.1
                else if (in.mouseDoubleClicked[0] && en.kind == reflect::AssetKind::Sound) openSound(en.id);  // T25.6
                else if (in.mouseDoubleClicked[0] && en.kind == reflect::AssetKind::Sprite) openSprite(en.id);  // T25.7
                else if (in.mouseDoubleClicked[0] && en.kind == reflect::AssetKind::Script && script::isScriptPath(m_assets->script(en.id)->path) && !m_assets->script(en.id)->path.contains("://")) openTextFile(m_assets->script(en.id)->path);
                else if (in.mouseDoubleClicked[0] && en.kind == reflect::AssetKind::MaterialGraph)
                {
                    m_activeMatGraph = en.id;
                    m_selectedGraphNode = 0;
                    m_bottomTab = 3;
                }
                if (!in.mouseDown[0]) m_ui.drawText(m_ui.draw(), { t.x + 4, t.y + 4 }, kindName, st.textDim);
            }
        }
        if (entries.empty()) m_ui.textDim("No assets match.");
        m_ui.endChild();
        m_ui.endPanel();
    }

    void EditorApp::drawConsole(const Rect& r)
    {
        (void)r;
        if (m_ui.selectable("Info##ci", m_consoleInfo, 0, false)) m_consoleInfo = !m_consoleInfo;
        m_ui.sameLine(4);
        if (m_ui.selectable("Warnings##cw", m_consoleWarn, 0, false)) m_consoleWarn = !m_consoleWarn;
        m_ui.sameLine(4);
        if (m_ui.selectable("Errors##ce", m_consoleError, 0, false)) m_consoleError = !m_consoleError;
        m_ui.sameLine(8);
        if (m_ui.button("Clear")) Logger::instance().clear();
        m_ui.sameLine(8);
        m_ui.textDim("newest first");

        const ui::Style& st = m_ui.style();
        m_ui.beginChild("##log", { 0, 0 }, true);
        const std::vector<LogEntry> entries = Logger::instance().getEntriesCopy();
        u32 shown = 0;
        for (auto it = entries.rbegin(); it != entries.rend() && shown < 500; ++it)
        {
            const LogEntry& e = *it;
            const bool warn = e.level == LogLevel::Warning;
            const bool err = e.level >= LogLevel::Error;
            if ((warn && !m_consoleWarn) || (err && !m_consoleError) || (!warn && !err && !m_consoleInfo)) continue;
            const u32 color = err ? rgba(255, 110, 100) : (warn ? rgba(240, 200, 90) : (e.level <= LogLevel::Debug ? st.textDim : st.text));
            m_ui.text(std::format("{}  [{}]  {}", e.timestamp, e.category, e.message), color);
            ++shown;
        }
        m_ui.endChild();
    }

    void EditorApp::drawProfiler(const Rect& r)
    {
        (void)r;
        const ui::Style& st = m_ui.style();
        m_ui.beginChild("##profiler", { 0, 0 }, false);
        // Frame time history (oldest -> newest)
        std::array<f32, 240> ordered{};
        f32 maxMs = 1.0f;
        for (usize i = 0; i < ordered.size(); ++i)
        {
            ordered[i] = m_frameTimes[(m_frameTimeHead + i) % m_frameTimes.size()];
            maxMs = (std::max)(maxMs, ordered[i]);
        }
        m_ui.plotLines(std::format("Frame time  {:.2f} ms  ({:.0f} FPS)   CPU {:.2f} ms   max {:.1f} ms", 1000.0f / (std::max)(m_fpsSmoothed, 1.0f),
                           m_fpsSmoothed, m_cpuFrameMs, maxMs),
            ordered, 0.0f, (std::max)(maxMs * 1.1f, 20.0f), 70.0f * st.scale);

        gfx::GpuProfiler& gp = m_device->profiler();
        const auto& g = m_graph->stats();
        const auto mem = m_device->memory().stats();
        const auto as = m_assets->stats();
        m_ui.textf("GPU  graphics {:.3f} ms (frame span {:.3f})   async compute {:.3f} ms (+{:.3f} wait)   copy {:.3f} ms", gp.queueTimeMs(gfx::QueueType::Graphics),
            gp.queueSpanMs(gfx::QueueType::Graphics), gp.queueWorkMs(gfx::QueueType::Compute), gp.queueBarrierMs(gfx::QueueType::Compute), gp.queueTimeMs(gfx::QueueType::Copy));
        if (const gfx::FrameTimingStats t = m_pacer->stats(); t.shown > 0)  // T15.6
        {
            m_ui.textf("Input to display  {:.1f} ms (max {:.1f})  =  CPU {:.1f}  +  GPU {:.1f}  +  waiting {:.1f}      late start {:.1f} ms", t.latencyMs, t.latencyMaxMs, t.cpuMs, t.gpuMs, t.queueMs, t.delayMs);
            m_ui.textf("Pacing  frame {:.2f} ms, deviation {:.2f}   |   on the display ({:.0f} Hz) {:.2f} ms, deviation {:.2f}", t.frameMs, t.frameDeviationMs, t.refreshHz, t.displayMs, t.displayDeviationMs);
        }
        m_ui.textf("Render graph  {}/{} passes  {} batches  {} lists  {} barriers  transient {} -> {}  compile {:.3f} ms  record {:.3f} ms",
            g.declaredPasses - g.culledPasses, g.declaredPasses, g.batches, g.commandLists, g.barriers, formatBytes(g.transientBytesRequested),
            formatBytes(g.transientBytesAllocated), g.compileMs, g.recordMs);
        m_ui.textf("VRAM  {} used / {} reserved   process {} of budget {}", formatBytes(mem.usedBytes), formatBytes(mem.reservedBytes),
            formatBytes(mem.currentUsageBytes), formatBytes(mem.budgetBytes));
        {   // T15.5
            const gfx::VramBudget& vb = m_device->vram();
            m_ui.textf("Memory budget  {}   {} allowed   {} outside the pools   quality step {} of {}", vb.enabled() ? "on" : "off", formatBytes(vb.state().budget), formatBytes(vb.state().fixed),
                vb.pressure(), gfx::VramBudget::kMaxPressure);
            for (const gfx::VramBudget::Pool& p : vb.pools())
                if (p.maximum > 0) m_ui.textf("  {}  {} used   {} wanted   {} at most", p.name, formatBytes(p.used), formatBytes(p.wanted), formatBytes((std::min)(p.maximum, vb.enabled() ? p.limit : ~0ull)));
            const auto owners = m_device->memory().owners();
            for (usize i = 0; i < (std::min<usize>)(owners.size(), 8); ++i) m_ui.textf("  {}  {}", owners[i].name, formatBytes(owners[i].bytes));
        }
        m_ui.textf("Geometry pool  {} / {} vertices   {} / {} indices   |   {} meshes  {} materials  {} textures", as.verticesUsed, as.verticesCapacity,
            as.indicesUsed, as.indicesCapacity, as.meshes, as.materials, as.textures);
        m_ui.spacing();
        m_ui.heading("GPU passes");
        f64 frameMs = 0.01;
        for (const auto& res : gp.results()) frameMs = (std::max)(frameMs, res.startMs + res.durationMs);
        for (const auto& res : gp.results())
        {
            const Rect row = m_ui.allocate(m_ui.availableWidth(), m_ui.frameHeight());
            ui::DrawList& dl = m_ui.draw();
            dl.rectFilled(row, st.frameBg);
            const f32 x0 = row.x + row.w * 0.45f, w = row.w * 0.55f - 4;
            const f32 bx = x0 + static_cast<f32>(res.startMs / frameMs) * w;
            const f32 bw = (std::max)(2.0f, static_cast<f32>(res.durationMs / frameMs) * w);
            dl.rectFilled({ bx, row.y + 3, bw, row.h - 6 }, res.queue == gfx::QueueType::Compute ? rgba(90, 160, 230) : st.accentDim);
            m_ui.drawText(dl, { row.x + 4 + res.depth * 12.0f, row.y + st.framePadding },
                std::format("{}  {:.3f} ms", res.name, res.durationMs), res.queue == gfx::QueueType::Compute ? rgba(140, 195, 255) : st.text, x0 - 4);
        }
        m_ui.endChild();
    }

    // =================================================================================
    // Multi-viewport & status bar
    // =================================================================================
    void EditorApp::drawViewport(const Rect& r)
    {
        const f32 gap = 2.0f * m_ui.style().scale;
        m_viewportRect = r;
        if (const u32 n = playerViews(); n > 1)  // T25.7
        {
            for (u32 i = 0; i < n; ++i)
            {
                const game::PlayerView& v = m_players.views()[i];
                const f32 x0 = std::round(v.x * r.w) + (v.x > 0 ? gap * 0.5f : 0), y0 = std::round(v.y * r.h) + (v.y > 0 ? gap * 0.5f : 0);
                drawViewportPane(i, { r.x + x0, r.y + y0, std::round((v.x + v.w) * r.w) - (v.x + v.w < 1 ? gap * 0.5f : 0) - x0, std::round((v.y + v.h) * r.h) - (v.y + v.h < 1 ? gap * 0.5f : 0) - y0 });
            }
            drawGameUi(r);
        }
        else if (n == 1 || m_viewportLayout == ViewportLayout::Single)
        {
            drawViewportPane(0, r);
        }
        else if (m_viewportLayout == ViewportLayout::Split2)
        {
            const f32 hw = (r.w - gap) * 0.5f;
            drawViewportPane(0, { r.x, r.y, hw, r.h });
            drawViewportPane(1, { r.x + hw + gap, r.y, r.w - hw - gap, r.h });
        }
        else
        {
            const f32 hw = (r.w - gap) * 0.5f;
            const f32 hh = (r.h - gap) * 0.5f;
            drawViewportPane(0, { r.x, r.y, hw, hh });
            drawViewportPane(1, { r.x + hw + gap, r.y, r.w - hw - gap, hh });
            drawViewportPane(2, { r.x, r.y + hh + gap, hw, r.h - hh - gap });
            drawViewportPane(3, { r.x + hw + gap, r.y + hh + gap, r.w - hw - gap, r.h - hh - gap });
        }
        if (!m_window->input().mouseDown[0]) m_dragAsset = 0;
    }

    bool EditorApp::paintCloth(u32 viewport, bool hovered)
    {
        if (m_clothPaint == ecs::kNullEntity) return false;
        auto& reg = m_scene.registry();
        auto* cloth = m_scene.isValid(m_clothPaint) ? reg.tryGet<ClothComponent>(m_clothPaint) : nullptr;
        const auto* mr = cloth ? reg.tryGet<MeshRendererComponent>(m_clothPaint) : nullptr;
        const content::MeshAsset* mesh = mr ? m_assets->mesh(mr->mesh.id) : nullptr;
        if (!cloth || m_clothPaint != m_selected || !mesh)
        {
            if (cloth) cloth->painting = false;
            m_clothPaint = ecs::kNullEntity;
            return false;
        }
        cloth->painting = true;
        const auto* skin = reg.tryGet<SkinnedMeshComponent>(m_clothPaint);
        const std::vector<Vec3> pose = world::clothPose(*mesh, skin ? std::span<const Mat4>(skin->skinMatrices) : std::span<const Mat4>(), m_scene.transform(m_clothPaint).world);
        std::vector<f32> freedom = world::unpackClothPaint(cloth->paint, pose.size());
        if (freedom.empty()) freedom = world::clothDefaultFreedom(mesh->cpuVertices, cloth->pinned);
        const std::span<const u32> indices = std::span(mesh->cpuIndices).first(mesh->lods.empty() ? mesh->cpuIndices.size() : (std::min)(mesh->cpuIndices.size(), static_cast<usize>(mesh->lods[0].indexCount)));
        const auto color = [](f32 f) { return ui::rgba(static_cast<u8>(235.0f - 175.0f * f), static_cast<u8>(60.0f + 170.0f * f), 70); };  // red stays, green hangs
        for (usize t = 0; t + 2 < indices.size(); t += 3)
            m_brushOverlay.line(pose[indices[t]], pose[indices[t + 1]], color((freedom[indices[t]] + freedom[indices[t + 1]]) * 0.5f));

        const platform::InputState& in = m_window->input();
        Vec3 from{}, along{}, hit{};
        if (!hovered || m_flying || !screenRay(viewport, in.mouseX, in.mouseY, from, along) || !world::raycastCloth(pose, indices, from, along, hit)) return false;
        const EditorCamera& cam = m_viewports[viewport].camera;
        m_brushOverlay.circle(hit, cam.right(), cam.up(), m_clothBrushRadius, color(m_clothBrushValue), true, 32);
        if (in.mousePressed[0] && !in.alt) beginEdit("Paint Cloth");
        if (in.mouseDown[0] && !in.alt)
        {
            world::brushCloth(pose, freedom, hit, m_clothBrushRadius, m_clothBrushValue, m_clothBrushStrength * m_dt * 20.0f);
            cloth->paint = world::packClothPaint(freedom);
            ++cloth->paintRevision;
            m_dirty = true;
        }
        return true;
    }

    // T24.4: the HUD and the menu of the game
    void EditorApp::drawGameUi(const Rect& r)
    {
        const platform::InputState& in = m_window->input();
        const auto cameraOf = [&](u32 i) {
            const EditorCamera& c = m_viewports[i].camera;
            achui::Camera k{ c.position, c.forward(), c.up(), c.fovDegrees * kDegToRad };
            if (playerViews() > 1) { const game::PlayerView& v = m_players.views()[i]; k.part = { v.x, v.y, v.w, v.h }; }
            return k;
        };
        game::GameScreens::Frame f;
        f.input = m_gameKeys ? &in : nullptr;
        f.x = r.x; f.y = r.y; f.width = r.w; f.height = r.h; f.dpiScale = m_ui.style().scale;
        f.dt = m_paused ? 0.0f : m_dt;
        f.gpuMs = static_cast<f32>(m_device->profiler().queueSpanMs(gfx::QueueType::Graphics));
        f.camera = cameraOf(0);
        for (u32 i = 1; i < playerViews(); ++i) f.more.push_back(cameraOf(i));
        f.escapeOpensMenu = false;  // it ends play mode; the gamepad's Start opens it
        m_game->ui().update(f);
        ui::DrawList& dl = m_ui.draw();
        dl.pushClip(r);
        m_game->ui().draw(m_ui);
        dl.popClip();
    }

    void EditorApp::drawViewportPane(u32 idx, const Rect& r)
    {
        ViewportPane& pane = m_viewports[idx];
        pane.rect = r;
        ensureViewportTarget(idx, static_cast<u32>(r.w), static_cast<u32>(r.h));
        ui::DrawList& dl = m_ui.draw();
        if (!m_options.noWorld) dl.image(r, m_device->get(pane.texture).srv);

        const platform::InputState& in = m_window->input();
        const bool gameHere = m_playing && (idx == 0 || playerViews() > 1);
        const bool hovered = m_ui.isHovering(r) && !m_ui.anyItemActive() && !(gameHere && m_game->ui().takesInput());  // T24.4: then the mouse is the game's
        pane.hovered = hovered;
        if (hovered && (in.mousePressed[0] || in.mousePressed[1] || in.mousePressed[2])) m_activeViewport = idx;

        updateCamera(idx, m_dt, hovered || (m_flying && m_flyingViewport == idx));

        // Interactive terrain brush sculpting / layer painting when selected Terrain has sculptMode enabled
        bool terrainSculpting = false;
        if (hovered && !m_flying && m_scene.isValid(m_selected))
        {
            if (auto* tc = m_scene.registry().tryGet<TerrainComponent>(m_selected); tc && tc->sculptMode)
            {
                Vec3 ro{}, rd{};
                Vec3 hit{};
                if (screenRay(idx, in.mouseX, in.mouseY, ro, rd) &&
                    world::raycastTerrain(*tc, m_scene.transform(m_selected).world, ro, rd, hit))
                {
                    m_terrainBrushValid  = true;
                    m_terrainBrushHit    = hit;
                    m_terrainBrushRadius = tc->brushRadius;
                    terrainSculpting     = true;
                    if (in.mouseDown[0] && !in.alt)
                    {
                        world::applyTerrainBrush(*tc, m_scene.transform(m_selected).world, hit, m_dt, *m_assets, *m_device);
                    }
                }
            }
        }
        if (hovered && !m_flying && m_scene.isValid(m_selected))
        {
            // T11.1: the same brushes on the tiles of a large terrain. Strokes are not part of undo.
            if (auto* tc = m_scene.registry().tryGet<LargeTerrainComponent>(m_selected); tc && tc->sculptMode && tc->store)
            {
                Vec3 ro{}, rd{};
                f32 distance = 0.0f;
                const TransformComponent& tr = m_scene.transform(m_selected);
                if (screenRay(idx, in.mouseX, in.mouseY, ro, rd) && world::raycastLargeTerrain(*tc, tr, DVec3(ro), rd, 4000.0f, distance, tc->brushMode >= TerrainBrushMode::Hole))
                {
                    const DVec3 hit = DVec3(ro) + DVec3(rd * distance);
                    m_terrainBrushValid  = true;
                    m_terrainBrushHit    = hit.toFloat();
                    m_terrainBrushRadius = tc->brushRadius;
                    terrainSculpting     = true;
                    if (in.mouseDown[0] && !in.alt)
                    {
                        world::applyLargeTerrainBrush(*tc, tr, hit, m_dt);
                        m_dirty = true;
                    }
                }
            }
        }
        if (idx == m_activeViewport && paintCloth(idx, hovered)) terrainSculpting = true;  // T13.5
        if (idx == m_activeViewport && paintClothTool(idx, hovered)) terrainSculpting = true;  // T23.2
        if (idx == m_activeViewport && paintWeights(idx, hovered)) terrainSculpting = true;  // T23.3
        if (idx == m_activeViewport && paintPlantsInView(idx, hovered)) terrainSculpting = true;  // T25.3
        if (idx == m_activeViewport && paintTilesInView(idx, hovered)) terrainSculpting = true;  // T25.7
        if (!terrainSculpting && idx == m_activeViewport) m_terrainBrushValid = false;

        if (!terrainSculpting && (idx == m_activeViewport || hovered)) updateGizmo(idx, hovered && m_make.side < 0);
        if (!terrainSculpting && idx == m_activeViewport && pullBlock(idx, hovered)) terrainSculpting = true;  // T25.3
        if (!terrainSculpting && idx == m_activeViewport && m_gizmoDragAxis < 0 && drawSpline(idx, hovered)) terrainSculpting = true;

        if (!terrainSculpting && pickBone(idx, hovered)) terrainSculpting = true;  // T23.3
        // Click-to-select (GPU picking, resolved a couple of frames later)
        if (!terrainSculpting && hovered && in.mousePressed[0] && !in.alt && m_gizmoHoverAxis < 0 && m_gizmoDragAxis < 0)
        {
            m_clickPending = true;
            m_clickStart = { in.mouseX, in.mouseY };
        }
        // T25.3: a frame around things
        if (m_clickPending && idx == m_activeViewport && !gameHere && (m_make.frame || (Vec2{ in.mouseX, in.mouseY } - m_clickStart).length() >= 5.0f))
        {
            const f32 x0 = (std::min)(in.mouseX, m_clickStart.x), y0 = (std::min)(in.mouseY, m_clickStart.y);
            const Rect frame{ x0, y0, std::abs(in.mouseX - m_clickStart.x), std::abs(in.mouseY - m_clickStart.y) };
            m_make.frame = in.mouseDown[0];
            dl.rectFilled(frame, ui::rgba(110, 180, 255, 40));
            dl.rect(frame, ui::rgba(110, 180, 255));
            if (!in.mouseDown[0])
            {
                m_clickPending = false;
                std::vector<EntityId> list = in.ctrl || in.shift ? selection() : std::vector<EntityId>{};
                m_scene.registry().each<MeshRendererComponent, TransformComponent>([&](EntityId e, const MeshRendererComponent& mr, const TransformComponent& t) {
                    const content::MeshAsset* mesh = mr.visible && !mr.hiddenHere ? m_assets->mesh(mr.mesh.id) : nullptr;
                    if (!mesh) return;
                    for (u32 i = 0; i < 8; ++i)  // all of it
                    {
                        const Vec3 c = t.world.transformPoint({ i & 1 ? mesh->bounds.max.x : mesh->bounds.min.x, i & 2 ? mesh->bounds.max.y : mesh->bounds.min.y, i & 4 ? mesh->bounds.max.z : mesh->bounds.min.z });
                        if (Vec2 s{}; !worldToScreen(idx, c, s) || !frame.contains(s.x, s.y)) return;
                    }
                    const EntityId p = pickable(e);
                    if (m_scene.isValid(p) && std::ranges::find(list, p) == list.end()) list.push_back(p);
                });
                selectAll(list);
            }
        }
        if (m_clickPending && in.mouseReleased[0] && idx == m_activeViewport)
        {
            m_clickPending = false;
            if ((Vec2{ in.mouseX, in.mouseY } - m_clickStart).length() < 5.0f && r.contains(in.mouseX, in.mouseY))
            {
                m_pickMore = in.ctrl || in.shift;  // T25.3
                m_renderer->requestPick(static_cast<u32>(in.mouseX - r.x), static_cast<u32>(in.mouseY - r.y), idx);
            }
        }

        // Drop assets from the content browser
        if (m_dragAsset && in.mouseReleased[0] && r.contains(in.mouseX, in.mouseY))
        {
            const reflect::AssetKind kind = m_assets->kindOf(m_dragAsset);
            if (kind == reflect::AssetKind::Mesh)
            {
                beginEdit("Spawn");
                const EntityId e = createPrimitive(m_assets->nameOf(m_dragAsset), m_dragAsset, 0);
                m_activeViewport = idx;
                placeNew(e, in.mouseX, in.mouseY);  // T25.3: onto what is below the mouse
                select(e);
            }
            else if (kind == reflect::AssetKind::Class)
            {
                const DVec3 pos = placeBelow(idx, in.mouseX, in.mouseY);
                placeClass(m_dragAsset, pos);
            }
            else if (kind == reflect::AssetKind::Sprite) placeSprite(m_dragAsset, placeBelow(idx, in.mouseX, in.mouseY), false);  // T25.7
            else if (kind == reflect::AssetKind::Sound || kind == reflect::AssetKind::Audio) placeSound(m_dragAsset, placeBelow(idx, in.mouseX, in.mouseY));  // T25.6
            else if (kind == reflect::AssetKind::Effect) placeEffect(m_dragAsset, placeBelow(idx, in.mouseX, in.mouseY));  // T25.5
            else if (kind == reflect::AssetKind::Prefab)
            {
                const DVec3 pos = placeBelow(idx, in.mouseX, in.mouseY);
                beginEdit("Instantiate Prefab");
                select(world::instantiatePrefab(m_scene, *m_assets, m_dragAsset, pos));
            }
            else if (kind == reflect::AssetKind::Material)
            {
                // CPU ray vs world bounds: assign to the closest object under the cursor.
                Vec3 o, d;
                if (screenRay(idx, in.mouseX, in.mouseY, o, d))
                {
                    EntityId best = ecs::kNullEntity;
                    f32 bestT = 1e30f;
                    m_scene.registry().each<MeshRendererComponent, TransformComponent>([&](EntityId e, MeshRendererComponent& mr, TransformComponent& tr) {
                        const content::MeshAsset* mesh = m_assets->mesh(mr.mesh.id);
                        if (!mesh || !mr.visible) return;
                        const AABB b = mesh->bounds.transformed(tr.world);
                        f32 t0 = 0.0f, t1 = 1e30f;
                        for (int a = 0; a < 3; ++a)
                        {
                            const f32 inv = 1.0f / (std::abs(d[a]) > 1e-8f ? d[a] : 1e-8f);
                            f32 ta = (b.min[a] - o[a]) * inv, tb = (b.max[a] - o[a]) * inv;
                            if (ta > tb) std::swap(ta, tb);
                            t0 = (std::max)(t0, ta);
                            t1 = (std::min)(t1, tb);
                        }
                        if (t0 <= t1 && t0 < bestT) { bestT = t0; best = e; }
                    });
                    if (m_scene.isValid(best))
                    {
                        beginEdit("Assign Material");
                        m_scene.registry().get<MeshRendererComponent>(best).material.id = m_dragAsset;
                        select(best);
                    }
                }
            }
        }
        if (m_dragAsset && in.mouseDown[0] && r.contains(in.mouseX, in.mouseY))
        {
            const std::string hint = std::format("Drop {}", m_assets->nameOf(m_dragAsset));
            m_ui.drawText(dl, { in.mouseX + 14, in.mouseY + 8 }, hint, m_ui.style().accent);
        }

        if (gameHere && playerViews() <= 1) drawGameUi(r);

        // Overlay text & active border
        const ui::Style& st = m_ui.style();
        const char* projName = pane.projection == ViewportProjection::Perspective ? "Perspective"
                             : (pane.projection == ViewportProjection::Top ? "Top (Ortho)"
                             : (pane.projection == ViewportProjection::Front ? "Front (Ortho)" : "Right (Ortho)"));
        const std::string info = m_playing && !m_ownPanes.empty() && idx < m_players.views().size() ? std::format("Player {}", m_players.views()[idx].player + 1)  // T25.7
            : pane.projection == ViewportProjection::Perspective
            ? std::format("{}  |  {}  |  speed {:.1f} m/s  |  {} entities", projName, render::debugViewName(m_renderSettings.debugView), pane.camera.speed, m_scene.entityCount())
            : std::format("{}  |  zoom {:.1f} m", projName, pane.orthoHeight);
        const Rect badge{ r.x + 6, r.y + 6, (std::min)(m_ui.textWidth(info) + 12, (std::max)(0.0f, r.w - 12)), m_font.lineHeight() + 6 };
        dl.pushClip(r);
        dl.rectFilled(badge, rgba(0, 0, 0, 140));
        m_ui.drawText(dl, { badge.x + 6, badge.y + 3 }, info, rgba(230, 230, 230), badge.right() - 4);
        dl.popClip();
        if (viewportCount() > 1)
        {
            dl.rect(r, idx == m_activeViewport ? st.accent : st.border, idx == m_activeViewport ? 2.0f : 1.0f);
            // Click badge to cycle projection mode
            if (in.mousePressed[0] && badge.contains(in.mouseX, in.mouseY))
            {
                pane.projection = static_cast<ViewportProjection>((static_cast<u8>(pane.projection) + 1) % 4);
                pane.cameraCut  = true;
            }
        }
        if (m_playing && idx == 0)
        {
            dl.rect(r, st.accent, 2.0f);
            if (idx == 0)  // T24.2
                for (const auto& x : m_mindTexts)
                    if (Vec2 at{}; worldToScreen(idx, x.at.toFloat(), at))
                    {
                        const f32 w = m_ui.textWidth(x.text);
                        m_ui.drawText(m_ui.draw(), { at.x - w * 0.5f, at.y }, x.text, x.color);
                    }
            const std::string p = m_paused ? "PAUSED" : "PLAYING";
            m_ui.drawText(dl, { r.right() - m_ui.textWidth(p) - 12, r.y + 9 }, p, st.accent);
        }
        if (m_flying && m_flyingViewport == idx)
        {
            m_ui.drawText(dl, { r.x + 12, r.bottom() - m_font.lineHeight() - 8 }, "WASD/QE move  |  Shift fast  |  wheel speed", rgba(230, 230, 230));
        }
    }

    void EditorApp::drawStatusBar(const Rect& r)
    {
        const ui::Style& st = m_ui.style();
        ui::DrawList& dl = m_ui.draw();
        dl.rectFilled(r, m_playing ? st.accentDim : st.headerBg);
        const std::string left = m_statusTime > 0 ? m_status : std::string("Ready");
        m_ui.drawText(dl, { r.x + st.padding, r.y + (r.h - m_font.lineHeight()) * 0.5f }, left, st.text);
        const std::string right = std::format("{}{}  |  undo {}  |  {} entities  |  {:.0f} FPS",
            m_stage ? "Class " + m_stage->draft.name : (m_scenePath.empty() ? std::string("Untitled") : levelPath()), m_dirty ? " *" : "", m_undo.size(), m_scene.entityCount(), m_fpsSmoothed);
        m_ui.drawText(dl, { r.right() - m_ui.textWidth(right) - st.padding, r.y + (r.h - m_font.lineHeight()) * 0.5f }, right, st.textDim);
    }
}
