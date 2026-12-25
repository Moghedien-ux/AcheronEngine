// The "Game" tab of the bottom dock (T21.7): input actions, facts, levels and saves. It edits Content/Game.achgame, which is
// written as soon as a change is done.
#include "EditorApp.h"
#include <Acheron/Physics/CollisionShapes.h>
#include <Acheron/Game/Texts.h>
#include <Acheron/Core/JsonWriter.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/World/CreatureGenerator.h>
#include <Acheron/World/TreeGenerator.h>
#include <Acheron/World/LargeTerrain.h>
#include <Acheron/World/WorldMap.h>
#include <Acheron/World/CreatureGenerator.h>
#include <Acheron/World/TreeGenerator.h>
#include <algorithm>
#include <ctime>
#include <format>
#include <fstream>
#include <iterator>

namespace acheron::editor
{
    using ui::Rect;
    using namespace acheron::world;

    namespace
    {
        std::string joined(const std::vector<std::string>& keys)
        {
            std::string out;
            for (const std::string& k : keys) out += (out.empty() ? "" : " | ") + k;
            return out;
        }

        // False with the first name that is no key.
        bool split(const std::string& text, std::vector<std::string>& keys, std::string& wrong)
        {
            keys.clear();
            std::string word;
            for (usize i = 0; i <= text.size(); ++i)
            {
                if (i < text.size() && text[i] != '|' && text[i] != ',') { word += text[i]; continue; }
                const usize a = word.find_first_not_of(' '), b = word.find_last_not_of(' ');
                if (a != std::string::npos)
                {
                    std::string key = word.substr(a, b - a + 1);
                    if (key.size() == 1 && key[0] >= 'a' && key[0] <= 'z') key[0] = static_cast<char>(key[0] - 32);
                    if (platform::inputCode(key) == 0) { wrong = key; return false; }
                    if (std::find(keys.begin(), keys.end(), key) == keys.end()) keys.push_back(std::move(key));
                }
                word.clear();
            }
            return true;
        }
    }

    std::string EditorApp::levelPath() const
    {
        if (m_stage) return "class";
        if (m_scenePath.empty()) return "unsaved";
        std::error_code ec;
        const std::filesystem::path root = std::filesystem::weakly_canonical(m_assets->contentRoot().empty() ? "." : m_assets->contentRoot(), ec);
        const std::filesystem::path file = std::filesystem::weakly_canonical(m_scenePath, ec).lexically_relative(root);
        return file.empty() || *file.begin() == ".." ? std::filesystem::path(m_scenePath).generic_string() : file.generic_string();
    }

    std::filesystem::path EditorApp::levelFile(const std::string& level) const
    {
        const std::filesystem::path p(level);
        return p.is_absolute() ? p : std::filesystem::path(m_assets->contentRoot()) / p;
    }

    void EditorApp::setUpGame()
    {
        m_game = std::make_unique<game::GameSession>(game::GameSystems{ m_scene, *m_assets, m_entities, m_physics, m_scripts, m_audio, m_jobs });
        m_game->ui().live = m_live.get();  // T26.9
        m_net = std::make_unique<net::NetGame>(game::GameSystems{ m_scene, *m_assets, m_entities, m_physics, m_scripts, m_audio, m_jobs }, *m_game);  // T25.8
        m_net->defaults = m_options.net.options;
        m_net->logFile  = m_options.net.log;
        m_net->tell     = [this](const std::string& what) { notify(what); };
        if (!m_options.net.join.empty()) m_joinAddress = m_options.net.join;
        (void)m_game->project.load(levelFile("Content/Game.achgame"));
        m_game->controls = m_game->project.input;
        physics::setRules(m_game->project.physics);  // T25.1
        m_game->folder   = m_options.saveDir.empty() ? std::filesystem::path(m_options.project) / "Saved" : std::filesystem::path(m_options.saveDir);
        m_window->setInputMap(&m_game->controls);
        m_entities.facts.declare(m_game->project.facts);
        m_game->ui().setUpload([this](ui::Font& f) { m_uiRenderer->uploadFont(f); });
        m_game->ui().graphics = &m_renderSettings;
        m_game->ui().showHud = !m_options.noHud;
        game::texts().remember = true;  // T25.10: what has no translation is listed in the Languages tab
        if (!m_options.language.empty()) m_playLanguage = m_options.language;
        m_game->ui().options.language = m_playLanguage;
        game::loadLanguages(*m_assets, m_game->project.language);
        (void)game::texts().use(m_playLanguage);
        m_game->cannotSave = [this]() -> std::string {
            if (m_stage) return "this is the class editor";
            return {};
        };
        m_game->readLevel = [this](const std::string& level) -> std::optional<JsonValue> {
            std::ifstream f(levelFile(level), std::ios::binary);
            if (!f)
            {
                if (const auto made = levelPiece(level)) return *made;  // T25.4: one of a demo
                return std::nullopt;
            }
            auto json = JsonValue::parse(std::string{ std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>() });
            if (!json) { ACH_LOG_WARN("Game", "'{}': {}", level, json.error()); return std::nullopt; }
            content::deserializeMaterialGraphs(*m_assets, (*json)["materialGraphs"]);
            m_assets->deserializeMaterials((*json)["materials"]);
            return std::move(*json);
        };
        m_game->stream().readPiece = [this](const std::string& level) -> std::optional<JsonValue> {  // T25.4
            const auto document = levelPiece(level);
            return document ? std::optional<JsonValue>(*document) : std::nullopt;
        };
        m_game->opened = [this](const std::string& level, bool terrainsKept) {
            if (!terrainsKept) world::loadTerrainEdits(m_scene, levelFile(level));
            m_selected = ecs::kNullEntity;
            m_gizmoDragAxis = -1;
            m_eulerCache.clear();
            m_heroSeen = ecs::kNullEntity;
            m_gameCamera.reset();
            m_viewTaken = false;
            for (ViewportPane& vp : m_viewports) vp.cameraCut = true;
        };
    }

    // The project's levels as scenes of their own, for a package. `keep` owns them.
    void EditorApp::packageLevels(content::PackageOptions& options, std::vector<std::unique_ptr<world::Scene>>& keep)
    {
        options.startLevel = levelPath();
        options.project    = json::write(m_game->project.toJson(), false);
        // The project's, and those that are parts of others (T25.4).
        std::vector<std::string> levels = m_game->project.levels;
        for (const game::AddOn& a : m_game->project.addOns) if (options.addOn && a.name == options.partName) levels.insert(levels.end(), a.levels.begin(), a.levels.end());  // T26.14
        const auto need = [&](const world::Scene& s) { for (const std::string& l : world::levelsInside(s)) if (std::find(levels.begin(), levels.end(), l) == levels.end()) levels.push_back(l); };
        need(m_scene);
        for (usize i = 0; i < levels.size(); ++i)
        {
            const std::string level = levels[i];
            if (level == options.startLevel) continue;
            const std::optional<JsonValue> document = m_game->readLevel(level);
            auto scene = std::make_unique<world::Scene>();
            if (!document || !scene->deserializeDocument(*document, &m_assets->resolver())) { ACH_LOG_ERROR("Packager", "The level '{}' cannot be read.", level); continue; }
            world::loadTerrainEdits(*scene, levelFile(level));
            world::updateLargeTerrains(*scene, *m_assets, *m_device, -1.0);
            world::loadReferencedTrees(*scene, *m_assets);
            world::loadReferencedCreature(*scene, *m_assets);
            scene->updateTransforms();
            need(*scene);
            options.levels.push_back({ level, scene.get() });
            keep.push_back(std::move(scene));
        }
    }

    content::PackageResult EditorApp::packageGame(const std::string& folder, const std::string& name, const std::string& given, const std::string& addOn)
    {
        world::loadReferencedTrees(m_scene, *m_assets);  // T16.2: before the first frame they are not registered yet, and would be saved without a name
        world::loadReferencedCreature(m_scene, *m_assets);
        content::PackageOptions po{};
        po.clusterHierarchies = m_renderSettings.cookClusterHierarchies;
        po.clusterStreaming   = m_renderSettings.cookClusterStreaming;
        po.pakTextures        = m_renderSettings.cookPakTextures;
        po.compress           = m_renderSettings.cookCompress;
        po.pipelines = &m_device->pipelines();
        po.outputDir = folder;
        po.gameName  = name;
        po.partFor   = given;
        po.addOn     = !addOn.empty();
        po.partName  = addOn;
        if (po.addOn && std::none_of(m_game->project.addOns.begin(), m_game->project.addOns.end(), [&](const game::AddOn& a) { return a.name == addOn; }))
        {
            content::PackageResult none;
            none.error = std::format("the project has no add-on '{}'; they are made in the Game panel, Levels and Saves", addOn);
            return none;
        }
        std::vector<std::unique_ptr<world::Scene>> levels;
        packageLevels(po, levels);  // T21.7
        world::updateLargeTerrains(m_scene, *m_assets, *m_device, -1.0);  // T26.10: its tiles and the sculpted ones go along
        return content::packageStandaloneGame(m_scene, *m_assets, po);
    }

    // T26.15
    void EditorApp::takeMap(ecs::EntityId map)
    {
        if (m_playing || m_mapMaker.running()) return;
        auto& reg = m_scene.registry();
        if (!m_scene.isValid(map)) reg.each<WorldMapComponent>([&](EntityId e, const WorldMapComponent& m) {
            if (!m_scene.isValid(map) || m.size.x * m.size.z > reg.get<WorldMapComponent>(map).size.x * reg.get<WorldMapComponent>(map).size.z) map = e;
        });
        if (!m_scene.isValid(map))
        {
            // All of the level: its ground, or what stands in it. A sky or a sea of many kilometres does not count.
            AABB all;
            const auto add = [&](const AABB& b) { all.expand(b.min); all.expand(b.max); };
            reg.each<LargeTerrainComponent, TransformComponent>([&](EntityId, const LargeTerrainComponent& t, const TransformComponent& at) {
                const Vec3 c = world::largeTerrainCorner(t, at).toFloat();
                const f32 s = world::largeTerrainExtent(t);
                add({ c, c + Vec3{ s, 0, s } });
            });
            if (!all.isValid())
                reg.each<MeshRendererComponent, TransformComponent>([&](EntityId, const MeshRendererComponent& m, const TransformComponent& at) {
                    const content::MeshAsset* mesh = m_assets->mesh(m.mesh.id);
                    if (!mesh || !m.visible) return;
                    const AABB b = mesh->bounds.transformed(at.world);
                    if ((std::max)(b.max.x - b.min.x, b.max.z - b.min.z) < 3000.0f) add(b);
                });
            if (!all.isValid()) { notify("There is nothing a map could show"); return; }
            beginEdit("Create World Map");
            map = m_scene.createEntity("World Map");
            auto& m = reg.emplace<WorldMapComponent>(map);
            m.size = { std::ceil((std::max)(all.max.x - all.min.x, 16.0f)), 0.0f, std::ceil((std::max)(all.max.z - all.min.z, 16.0f)) };
            m_scene.transform(map).position = { (all.min.x + all.max.x) * 0.5f, 0.0f, (all.min.z + all.max.z) * 0.5f };
            m_scene.updateTransforms();
        }
        if (!m_mapMaker.begin(m_scene, map)) { notify("This map has no size"); return; }
        notify(std::format("Taking the map in {} pieces", m_mapMaker.pieces()));
    }

    void EditorApp::keepMap()
    {
        const EntityId e = m_mapMaker.map();
        auto* m = m_scene.isValid(e) ? m_scene.registry().tryGet<WorldMapComponent>(e) : nullptr;
        if (!m) return;
        // Its own file again; a picture from elsewhere is somebody's work and stays.
        std::string path = m->picture.isValid() ? m_assets->pathOf(m->picture.id) : std::string();
        const std::filesystem::path root = m_assets->contentRoot();
        std::error_code ec;
        if (!path.starts_with("Content/Maps/") || !path.ends_with(".png"))
        {
            const std::string level = m_scenePath.empty() ? "Level" : std::filesystem::path(m_scenePath).stem().string();
            path.clear();
            for (u32 i = 1; path.empty() || std::filesystem::exists(root / path, ec); ++i) path = i == 1 ? std::format("Content/Maps/{}.png", level) : std::format("Content/Maps/{} {}.png", level, i);
        }
        std::filesystem::create_directories(root / "Content/Maps", ec);
        if (!writeImagePngWic((root / path).string(), m_mapMaker.pixels().data(), m_mapMaker.width(), m_mapMaker.height(), static_cast<u64>(m_mapMaker.width()) * 4)) { notify(std::format("Cannot write {}", path)); return; }
        const u64 id = m_assets->reloadTextureFile(path, true);
        if (id == 0) { notify(std::format("Cannot read {}", path)); return; }
        if (m->picture.id != id) { beginEdit("Take the Map"); m->picture.id = id; }
        ACH_LOG_INFO("Studio", "MAP: {} is {} x {} pixels of {:.2f} m, in {} pieces.", path, m_mapMaker.width(), m_mapMaker.height(), m->size.x / static_cast<f32>(m_mapMaker.width()), m_mapMaker.pieces());
        notify(std::format("The map is in {}", path));
    }

    void EditorApp::makePart(const std::string& addOn)
    {
        const auto given = m_window->openFileDialog(L"The game as it was given out (game.achpak)\0game.achpak\0");
        if (!given) return;
        const auto to = m_window->saveFileDialog(L"Folder for the new files\0*.*\0", L"");
        if (!to) return;
        const auto res = packageGame(*to, "AcheronGame", std::filesystem::path(*given).parent_path().parent_path().string(), addOn);
        if (!res.ok) { notify(std::format("Not made: {}", res.error)); return; }
        notify(std::format("{} ({:.2f} MiB): {} new, {} changed, {} removed{}. Its folder goes over the game's.", res.pakPath, res.totalBytes / 1048576.0, res.part.added, res.part.changed, res.part.removed,
            res.part.left.empty() ? "" : std::format("; {} changed things of the game are left out, see the console", res.part.left.size())));
    }

    void EditorApp::drawGamePanel(const Rect& r)
    {
        game::GameProject& project = m_game->project;
        static const std::vector<std::string> tabs{ "Input", "Facts", "Levels and Saves", "Physics", "Multiplayer" };
        m_ui.tabBar("##gameTabs", tabs, m_gameTab);
        m_ui.pushId("game");
        m_ui.beginChild("##gameBody", { 0, 0 }, false);
        bool changed = false;
        if (m_gameTab == 0) changed = drawGameInput();
        else if (m_gameTab == 1) changed = drawGameFacts();
        else if (m_gameTab == 2) changed = drawGameLevels();
        else if (m_gameTab == 3) changed = drawGamePhysics();
        else drawMultiplayer();
        m_ui.endChild();
        m_ui.popId();
        (void)r;
        if (changed)
        {
            m_game->controls = project.input;
            physics::setRules(project.physics);
            m_gameDirty = true;
        }
        if (m_gameDirty && !m_ui.anyItemActive() && !m_ui.wantsKeyboard())
        {
            m_gameDirty = false;
            const std::filesystem::path file = levelFile("Content/Game.achgame");
            std::error_code ec;
            std::filesystem::create_directories(file.parent_path(), ec);
            if (project.save(file)) notify("Saved Content/Game.achgame");
        }
    }

    // T25.8: tries the game as several computers would play it.
    void EditorApp::drawMultiplayer()
    {
        const ui::Style& st = m_ui.style();
        net::NetOptions& o = m_net->defaults;
        if (!m_net->active())
        {
            m_ui.textWrapped("Several computers play one game: one is the server and decides, the others join it. A class says how it takes part: Class Settings, Network.", st.textDim);
            i32 port = o.port, most = static_cast<i32>(o.mostPlayers);
            m_ui.propertyLabel("Your Name");  (void)m_ui.inputText("##netName", o.name, true);
            m_ui.propertyLabel("Port");       if (m_ui.dragInt("##netPort", port, 1.0f, 1, 65535)) o.port = static_cast<u16>(port);
            m_ui.propertyLabel("Players");    if (m_ui.dragInt("##netMost", most, 0.1f, 1, platform::kMostPlayers)) o.mostPlayers = static_cast<u32>(most);
            m_ui.checkbox("Only This Computer", o.onlyThisComputer);
            m_ui.tooltip("Nobody in the network can reach the game, and Windows does not ask for a permission.");
            if (m_ui.button("Host")) { if (!m_playing) play(); m_net->askHost(); }
            m_ui.tooltip("Plays the level, and others can come");
            m_ui.sameLine(12);
            if (m_ui.button("Join")) { if (!m_playing) play(); m_net->askJoin(m_joinAddress); }
            m_ui.sameLine(6);
            (void)m_ui.inputText("##netAddress", m_joinAddress, true);
            if (m_ui.button("Search This Network")) m_net->search(o.port);
            for (const net::FoundGame& g : m_net->found())
                if (m_ui.button(std::format("{}  {}  {} of {}  {:.0f} ms##{}", g.name, std::filesystem::path(g.level).stem().string(), g.players, g.most, g.pingMs, g.address.text()))) { m_joinAddress = g.address.text(); if (!m_playing) play(); m_net->askJoin(m_joinAddress); }
            if (!m_net->lastError().empty()) m_ui.textDim(m_net->lastError());
        }
        else
        {
            const net::NetStats& s = m_net->stats();
            const bool server = m_net->role() == net::Role::Server;
            m_ui.text(server ? std::format("Server at {}", m_net->address()) : m_net->waiting() ? std::string("Joining ...") : std::format("Player {} of a game at {}", m_net->myPlayer() + 1, m_joinAddress));
            for (const net::NetPlayer& p : m_net->players()) m_ui.textDim(std::format("{}  {}  {:.0f} ms", p.number + 1, p.name, p.pingMs));
            m_ui.textDim(std::format("{} shared entities, {} sent in the last round | {:.3f} ms", s.shared, s.sentNow, s.milliseconds));
            m_ui.textDim(std::format("{:.1f} KiB/s out, {:.1f} KiB/s in | loss {:.1f} %, jitter {:.1f} ms", s.link.sentKBs, s.link.receivedKBs, s.link.lossPercent, s.link.jitterMs));
            if (!server) m_ui.textDim(std::format("Others shown {:.0f} ms late | put right {} times, {:.3f} m on average", s.lateMs, s.corrected, s.correctedBy));
            if (server) { if (m_ui.button("Start a Second Player")) startSecondPlayer(); m_ui.tooltip("Another window of the Studio on this computer that joins this game"); m_ui.sameLine(12); }
            if (m_ui.button(server ? "Stop Hosting" : "Leave")) m_net->askLeave();
        }
        m_ui.separator();
        m_ui.textDim("A bad connection, to try the game with:");
        net::Weather w = m_net->active() ? m_net->weather() : o.weather;
        bool other = false;
        m_ui.propertyLabel("Delay (ms)");  other = m_ui.sliderFloat("##netDelay", w.delayMs, 0.0f, 500.0f, 0) || other;
        m_ui.propertyLabel("Uneven (ms)"); other = m_ui.sliderFloat("##netJitter", w.jitterMs, 0.0f, 200.0f, 0) || other;
        m_ui.propertyLabel("Lost (%)");    other = m_ui.sliderFloat("##netLoss", w.lossPercent, 0.0f, 50.0f, 1) || other;
        if (other) { o.weather = w; m_net->setWeather(w); }
        if (m_ui.checkbox("Own Character At Once", o.predict)) m_net->setPrediction(o.predict);
        m_ui.tooltip("Off: it waits for the server's answer, to see the difference");
    }

    void EditorApp::startSecondPlayer()
    {
        wchar_t exe[MAX_PATH]{};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring line = std::format(L"\"{}\" --join 127.0.0.1 --net-port {}", exe, m_net->defaults.port);
        if (!m_options.project.empty()) line += std::format(L" --project \"{}\"", std::filesystem::path(m_options.project).wstring());
        STARTUPINFOW si{ sizeof(si) };
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(exe, line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) { notify("The second window did not start"); return; }
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }

    bool EditorApp::drawGameInput()
    {
        platform::InputMap& map = m_game->project.input;
        const ui::Style& st = m_ui.style();
        const f32 wide = m_ui.availableWidth(), nameW = 110.0f * st.scale, labelW = 130.0f * st.scale, wayW = 40.0f * st.scale, removeW = 70.0f * st.scale;
        bool changed = false;
        m_ui.textWrapped("What the player can do. Scripts ask for the action: keyPressed(\"Interact\"), axis(\"Move\"). Keys: A-Z, 0-9, Space, Shift, MouseLeft, PadA ...; several with | between them.", st.textDim);
        // A field of its own width in a row.
        const auto field = [&](const std::string& id, f32 width, std::string& text) {
            const Rect box = m_ui.allocate(width, m_ui.frameHeight());
            m_ui.beginPanel(id + "box", { box.x - st.padding, box.y - st.padding, box.w + st.padding * 2, box.h + st.padding * 2 }, false, 0);
            const bool done = m_ui.inputText(id, text, true);
            m_ui.endPanel();
            return done;
        };
        const auto keysField = [&](const std::string& id, f32 width, platform::InputAction& a, usize way) {
            std::string text = joined(a.keys[way]);
            if (!field(id, width, text)) return false;
            std::vector<std::string> keys;
            std::string wrong;
            if (!split(text, keys, wrong)) { notify(std::format("'{}' is no key", wrong)); return false; }
            if (keys == a.keys[way]) return false;
            a.keys[way] = std::move(keys);
            return true;
        };
        const std::vector<platform::InputAction> actions = map.actions();
        for (platform::InputAction a : actions)
        {
            m_ui.pushId(a.name);
            const Rect name = m_ui.allocate(nameW, m_ui.frameHeight());
            m_ui.drawText(m_ui.draw(), { name.x, name.y + st.framePadding }, a.name, st.text, name.right());
            m_ui.sameLine(6);
            bool edited = field("##label", labelW, a.label);
            m_ui.tooltip("What the player reads");
            const f32 rest = wide - nameW - labelW - removeW - 24.0f;
            if (!a.stick)
            {
                m_ui.sameLine(6);
                edited = keysField("##keys", rest, a, 0) || edited;
            }
            else
            {
                m_ui.sameLine(6);
                const std::string stick = a.padStick == "left" ? "Left Stick" : (a.padStick == "right" ? "Right Stick" : "No Stick");
                if (m_ui.button(stick + "##stick", { rest, 0 }))
                {
                    a.padStick = a.padStick == "left" ? "right" : (a.padStick == "right" ? "" : "left");
                    edited = true;
                }
            }
            m_ui.sameLine(6);
            if (m_ui.button("Remove", { removeW, 0 })) { map.remove(a.name); changed = true; }
            else
            {
                if (a.stick)  // its keys in a row of their own
                {
                    const f32 each = (wide - nameW - 4 * 6.0f) / 4.0f - wayW;
                    (void)m_ui.allocate(nameW, m_ui.frameHeight());
                    for (usize w = 0; w < 4; ++w)
                    {
                        m_ui.sameLine(6);
                        const Rect way = m_ui.allocate(wayW, m_ui.frameHeight());
                        m_ui.drawText(m_ui.draw(), { way.x, way.y + st.framePadding }, platform::kStickWays[w], st.textDim, way.right());
                        m_ui.sameLine(0);
                        edited = keysField(std::format("##{}", platform::kStickWays[w]), each, a, w) || edited;
                    }
                }
                if (edited) changed = map.set(a) || changed;
            }
            m_ui.popId();
        }
        m_ui.separator();
        (void)field("##newAction", nameW + labelW, m_newAction);
        const auto add = [&](bool stick) {
            platform::InputAction a;
            a.name  = m_newAction;
            a.stick = stick;
            std::string error;
            if (map.find(a.name)) error = std::format("there is an action '{}' already", a.name);
            else if (map.set(a, &error)) { m_newAction.clear(); changed = true; }
            if (!error.empty()) notify(error);
        };
        m_ui.sameLine(6);
        if (m_ui.button("Add Button")) add(false);
        m_ui.sameLine(6);
        if (m_ui.button("Add Stick")) add(true);
        m_ui.sameLine(6);
        if (m_ui.button("Back to Standard")) { map = platform::InputMap::standard(); changed = true; }
        return changed;
    }

    // T25.1: colliders, joints and force zones of what is selected and hangs on it.
    void EditorApp::drawPhysicsOverlay(EntityId selected)
    {
        const ecs::Registry& reg = m_scene.registry();
        const u32 solid = ui::rgba(80, 230, 130, 210), trigger = ui::rgba(255, 180, 70, 200), joint = ui::rgba(255, 235, 90, 230), wind = ui::rgba(120, 200, 255, 220);
        std::vector<EntityId> todo{ selected };
        u32 lines = 0;
        for (usize n = 0; n < todo.size() && n < 128; ++n)
        {
            const EntityId e = todo[n];
            const std::vector<EntityId>& below = m_scene.childrenOf(e);
            todo.insert(todo.end(), below.begin(), below.end());
            const Mat4& w = m_scene.transform(e).world;
            const Vec3 ax = w.transformVector({ 1, 0, 0 }), ay = w.transformVector({ 0, 1, 0 }), az = w.transformVector({ 0, 0, 1 });
            const Vec3 scale{ ax.length(), ay.length(), az.length() }, x = ax.normalized(), y = ay.normalized(), z = az.normalized();
            const auto* col = reg.tryGet<ColliderComponent>(e);
            if (col)
            {
                const u32 c = col->isTrigger ? trigger : solid;
                const Vec3 p = w.transformPoint(col->offset);
                const auto* mr = reg.tryGet<MeshRendererComponent>(e);
                const content::MeshAsset* mesh = m_scene.mesh(col->mesh.id ? col->mesh.id : mr ? mr->mesh.id : 0);
                const bool shaped = (col->shape == ColliderShape::Hull || col->shape == ColliderShape::Mesh) && mesh && mesh->cpuIndices.size() >= 3;
                if (col->shape == ColliderShape::Sphere)
                {
                    const f32 r = col->radius * (std::max)({ scale.x, scale.y, scale.z });
                    m_overlay.circle(p, x, y, r, c);
                    m_overlay.circle(p, x, z, r, c);
                    m_overlay.circle(p, y, z, r, c);
                }
                else if (col->shape == ColliderShape::Capsule)
                {
                    const f32 r = col->radius * (std::max)(scale.x, scale.z), hh = (std::max)(col->height * scale.y * 0.5f - r, 0.0f);
                    m_overlay.circle(p + y * hh, x, z, r, c);
                    m_overlay.circle(p - y * hh, x, z, r, c);
                    for (const Vec3& side : { x, -x, z, -z }) m_overlay.line(p + side * r - y * hh, p + side * r + y * hh, c);
                    m_overlay.circle(p + y * hh, x, y, r, c);
                    m_overlay.circle(p - y * hh, z, y, r, c);
                }
                else if (shaped)
                {
                    const auto* rb = reg.tryGet<RigidBodyComponent>(e);
                    const auto at = [&](const Vec3& v) { return w.transformPoint(v + col->offset); };
                    if (col->shape == ColliderShape::Hull || (rb && rb->bodyType == RigidBodyType::Dynamic))
                    {
                        const auto hull = physics::hullOf(*mesh);
                        for (const auto& edge : hull->edges) m_overlay.line(at(hull->points[edge.a]), at(hull->points[edge.b]), c);
                    }
                    else
                    {
                        const auto tris = physics::collisionMeshOf(*mesh);
                        for (usize t = 0; t < tris->triangles() && lines < 6000; ++t)
                            for (u32 i = 0; i < 3; ++i)
                                if (tris->sharp[t] & (1u << i)) { m_overlay.line(at(tris->points[tris->indices[t * 3 + i]]), at(tris->points[tris->indices[t * 3 + (i + 1) % 3]]), c); ++lines; }
                    }
                }
                else m_overlay.box({ col->offset - col->halfExtents, col->offset + col->halfExtents }, w, c);
            }
            if (const auto* j = reg.tryGet<JointComponent>(e))
            {
                const Vec3 at = w.transformPoint(j->anchor), way = w.transformVector(j->axis).normalized();
                const Vec3 side = Vec3::cross(way, std::abs(way.y) < 0.9f ? Vec3{ 0, 1, 0 } : Vec3{ 1, 0, 0 }).normalized(), up = Vec3::cross(way, side);
                const EntityId other = m_scene.find(j->other);
                if (j->kind == JointKind::Hinge || j->kind == JointKind::Slider) m_overlay.line(at - way * 0.4f, at + way * 0.4f, joint, true);
                if (j->kind == JointKind::Slider && j->limited)
                    for (const f32 d : { j->low, j->high }) m_overlay.circle(at + way * (d - j->position), side, up, 0.08f, joint, true, 12);
                if (j->kind == JointKind::Hinge && j->limited)
                    for (const f32 d : { j->low, j->high })
                    {
                        const Vec3 arm = (w.getTranslation() - at) - way * Vec3::dot(w.getTranslation() - at, way);
                        const Vec3 flat = arm.lengthSq() > 1e-6f ? arm : side * 0.4f;
                        m_overlay.line(at, at + Quat::fromAxisAngle(way, (d - j->position) * kDegToRad).rotate(flat), joint, true);
                    }
                m_overlay.circle(at, side, up, 0.06f, joint, true, 16);
                m_overlay.circle(at, side, way, 0.06f, joint, true, 16);
                if (m_scene.isValid(other)) m_overlay.line(at, m_scene.transform(other).world.getTranslation(), joint, true);
            }
            // T25.2
            const auto arrowTo = [&](const Vec3& from, const Vec3& to, u32 color) {
                const Vec3 d = (to - from) * 0.25f, s = Vec3::cross(d, std::abs(d.y) < d.length() * 0.9f ? Vec3{ 0, 1, 0 } : Vec3{ 1, 0, 0 }) * 0.5f;
                m_overlay.line(from, to, color, true);
                m_overlay.line(to, to - d + s, color, true);
                m_overlay.line(to, to - d - s, color, true);
            };
            if (const auto* c = reg.tryGet<WheelComponent>(e); c && m_scene.isValid(m_scene.parentOf(e)))
            {
                const Mat4& p = m_scene.transform(m_scene.parentOf(e)).world;
                const Vec3 up = p.transformVector({ 0, 1, 0 }).normalized(), axle = p.transformVector({ std::cos(c->angle), 0, -std::sin(c->angle) }).normalized(), ahead = Vec3::cross(axle, up);
                const Vec3 at = w.getTranslation(), hub = c->held ? p.transformPoint(c->hub.toFloat()) : at;
                m_overlay.circle(at, up, ahead, c->radius, c->grounded ? solid : joint, true);
                m_overlay.line(hub - up * (c->travel * 0.5f), hub + up * (c->travel * 0.5f), joint, true);
                if (c->grounded) arrowTo(c->contact, c->contact + up * (c->load * 0.0002f), wind);
            }
            if (const auto* c = reg.tryGet<WingComponent>(e))
            {
                const Vec3 a = x * (c->span * 0.5f), b = z * (c->chord * 0.5f), at = w.getTranslation();
                m_overlay.line(at - a - b, at + a - b, wind, true); m_overlay.line(at - a + b, at + a + b, wind, true);
                m_overlay.line(at - a - b, at - a + b, wind, true); m_overlay.line(at + a - b, at + a + b, wind, true);
                if (c->force.lengthSq() > 1.0f) arrowTo(at, at + c->force * 0.001f, solid);
            }
            if (const auto* c = reg.tryGet<ThrusterComponent>(e))
                arrowTo(w.getTranslation(), w.getTranslation() + w.transformVector(c->direction).normalized() * (0.4f + 1.2f * std::abs(c->output)) * (c->output < 0.0f ? -1.0f : 1.0f), trigger);
            if (const auto* f = reg.tryGet<ForceZoneComponent>(e); f && col)
            {
                const Vec3 p = w.transformPoint(col->offset), way = w.transformVector(f->direction).normalized() * (f->strength < 0.0f ? -1.0f : 1.0f);
                const Vec3 side = Vec3::cross(way, std::abs(way.y) < 0.9f ? Vec3{ 0, 1, 0 } : Vec3{ 1, 0, 0 }).normalized(), up = Vec3::cross(way, side);
                const auto arrow = [&](const Vec3& from, const Vec3& to) {
                    const Vec3 d = (to - from) * 0.25f, s = Vec3::cross(d, std::abs(d.y) < d.length() * 0.9f ? Vec3{ 0, 1, 0 } : Vec3{ 1, 0, 0 }) * 0.5f;
                    m_overlay.line(from, to, wind, true);
                    m_overlay.line(to, to - d + s, wind, true);
                    m_overlay.line(to, to - d - s, wind, true);
                };
                for (const Vec3& o : { side, -side, up, -up })
                {
                    if (f->kind == ForceZoneKind::Wind) arrow(p + o * 0.5f - way * 0.5f, p + o * 0.5f + way * 0.5f);
                    else if (f->kind == ForceZoneKind::Pull) { if (f->strength >= 0.0f) arrow(p + o * 1.2f, p + o * 0.3f); else arrow(p + o * 0.3f, p + o * 1.2f); }
                    else arrow(p + o * 0.8f, p + o * 0.8f + Vec3::cross(way, o) * 0.8f);
                }
            }
        }
    }

    // T25.1: layers, which of them meet, and materials.
    bool EditorApp::drawGamePhysics()
    {
        physics::PhysicsRules& rules = m_game->project.physics;
        const ui::Style& st = m_ui.style();
        const f32 row = m_ui.frameHeight(), nameW = 150.0f * st.scale;
        bool changed = false;
        const auto field = [&](const std::string& id, f32 width, std::string& text) {
            const Rect box = m_ui.allocate(width, row);
            m_ui.beginPanel(id + "box", { box.x - st.padding, box.y - st.padding, box.w + st.padding * 2, box.h + st.padding * 2 }, false, 0);
            const bool done = m_ui.inputText(id, text, true);
            m_ui.endPanel();
            return done;
        };
        const auto value = [&](const std::string& id, f32 width, f32& v, f32 most) {
            std::string text = std::format("{:g}", v);
            if (!field(id, width, text)) return false;
            char* end = nullptr;
            const f32 x = std::strtof(text.c_str(), &end);
            if (end == text.c_str() || !std::isfinite(x)) return false;
            v = std::clamp(x, 0.0f, most);
            return true;
        };
        m_ui.textWrapped("Every collider lies on a layer. A box that is ticked: things on these two layers touch each other. Empty names are not used.", st.textDim);
        std::vector<u32> used;
        for (u32 i = 0; i < physics::kLayers; ++i) if (!rules.layers[i].empty()) used.push_back(i);
        for (const u32 i : used)
        {
            m_ui.pushId(std::format("layer{}", i));
            std::string name = rules.layers[i];
            if (field("##name", nameW, name) && name != rules.layers[i])
            {
                if (name.empty() && i == 0) notify("The first layer stays: colliders lie on it until told otherwise");
                else if (!name.empty() && rules.layer(name) < physics::kLayers) notify(std::format("there is a layer '{}' already", name));
                else { rules.layers[i] = name; changed = true; }
            }
            for (const u32 k : used)
            {
                if (k > i) break;
                m_ui.sameLine(4);
                bool meet = (rules.meets[i] >> k) & 1u;
                const Rect cell = m_ui.allocate(row, row);
                m_ui.beginPanel(std::format("meet{}box", k), { cell.x - st.padding, cell.y - st.padding, cell.w + st.padding * 2, cell.h + st.padding * 2 }, false, 0);
                if (m_ui.checkbox(std::format("##meet{}", k), meet)) { rules.setMeets(i, k, meet); changed = true; }
                m_ui.tooltip(std::format("{} and {}", rules.layers[i], rules.layers[k]));
                m_ui.endPanel();
            }
            m_ui.popId();
        }
        (void)field("##newLayer", nameW, m_newLayer);
        m_ui.sameLine(6);
        if (m_ui.button("Add Layer") && !m_newLayer.empty())
        {
            u32 at = 0;
            while (at < physics::kLayers && !rules.layers[at].empty()) ++at;
            if (rules.layer(m_newLayer) < physics::kLayers) notify(std::format("there is a layer '{}' already", m_newLayer));
            else if (at == physics::kLayers) notify("There are 16 layers at most");
            else { rules.layers[at] = m_newLayer; for (u32 k = 0; k < physics::kLayers; ++k) rules.setMeets(at, k, true); m_newLayer.clear(); changed = true; }
        }
        m_ui.separator();
        m_ui.textWrapped("Materials: friction (0 slides, 1 holds), bounce (0 .. 1) and density in kg per cubic metre. Where two meet, friction is the geometric mean and bounce the larger one.", st.textDim);
        const f32 numberW = 90.0f * st.scale;
        for (usize i = 0; i < rules.materials.size(); ++i)
        {
            physics::PhysicsMaterial& m = rules.materials[i];
            m_ui.pushId(std::format("material{}", i));
            std::string name = m.name;
            if (field("##name", nameW, name) && name != m.name && !name.empty())
            {
                if (rules.find(name)) notify(std::format("there is a material '{}' already", name));
                else { m.name = name; changed = true; }
            }
            m_ui.sameLine(6);
            changed = value("##friction", numberW, m.friction, 4.0f) || changed;
            m_ui.tooltip("Friction");
            m_ui.sameLine(6);
            changed = value("##bounce", numberW, m.restitution, 1.0f) || changed;
            m_ui.tooltip("Bounce");
            m_ui.sameLine(6);
            changed = value("##density", numberW, m.density, 100000.0f) || changed;
            m_ui.tooltip("Density, kg per cubic metre");
            m_ui.sameLine(6);
            const bool gone = m_ui.button("Remove");
            m_ui.popId();
            if (gone) { rules.materials.erase(rules.materials.begin() + static_cast<std::ptrdiff_t>(i)); changed = true; break; }
        }
        if (m_ui.button("Add Material"))
        {
            std::string name = "Material";
            for (u32 n = 2; rules.find(name); ++n) name = std::format("Material {}", n);
            rules.materials.push_back({ name });
            changed = true;
        }
        m_ui.sameLine(6);
        if (m_ui.button("Back to Standard##physics")) { rules = {}; changed = true; }
        return changed;
    }

    bool EditorApp::drawGameFacts()
    {
        game::Facts& facts = m_entities.facts;
        game::GameProject& project = m_game->project;
        bool changed = false;
        m_ui.textWrapped(m_playing ? "The facts of the running game. Changes made here are gone after Stop."
                               : "What the game remembers, with its value in a new game. Scripts: setFact(\"quest.bridge.done\", true), fact(\"coins\", 0), watchFact(\"quest.*\"). Names that begin with \"temp.\" are not saved.", m_ui.style().textDim);
        (void)m_ui.searchText("Search##facts", m_factSearch);
        std::string remove, changedName;
        game::FactValue changedValue;
        for (const auto& [name, f] : facts.all())
        {
            if (!m_factSearch.empty() && name.find(m_factSearch) == std::string::npos) continue;
            m_ui.pushId(name);
            const bool isStart = f.value == f.start;
            const std::string label = m_playing && !isStart ? name + " *" : name;
            game::FactValue v = m_playing ? f.value : f.start;
            bool edited = false;
            if (bool* b = std::get_if<bool>(&v)) edited = m_ui.checkbox(label, *b);
            else if (f64* n = std::get_if<f64>(&v))
            {
                std::string text = game::factToString(v);
                if (m_ui.inputText(label, text))
                {
                    char* end = nullptr;
                    const f64 x = std::strtod(text.c_str(), &end);
                    if (end != text.c_str() && x != *n) { *n = x; edited = true; }
                }
            }
            else edited = m_ui.inputText(label, std::get<std::string>(v));
            if (!f.note.empty()) m_ui.tooltip(f.note);
            if (edited) { changedName = name; changedValue = v; }
            if (!m_playing)
            {
                m_ui.sameLine(6);
                if (m_ui.button("Remove")) remove = name;
            }
            m_ui.popId();
        }
        if (m_playing)
        {
            if (!changedName.empty()) facts.set(changedName, changedValue);
            return false;
        }
        m_ui.separator();
        (void)m_ui.inputText("New Fact", m_newFact);
        (void)m_ui.inputText("Note##newFact", m_newFactNote);
        static const std::vector<std::string> kinds{ "Yes or No", "Number", "Text" };
        (void)m_ui.combo("Kind##newFact", m_newFactKind, kinds);
        const bool add = m_ui.button("Add Fact") && !m_newFact.empty();
        if (add || !remove.empty() || !changedName.empty())
        {
            JsonValue::Array list;
            for (const JsonValue& j : project.facts.asArray())
            {
                const std::string& name = j["name"].asString();
                if (name == remove || (add && name == m_newFact)) continue;
                JsonValue::Object o = j.asObject();
                if (name == changedName) o["value"] = game::factToJson(changedValue);
                list.emplace_back(std::move(o));
            }
            if (add)
            {
                JsonValue::Object o;
                o["name"]  = m_newFact;
                o["value"] = m_newFactKind == 0 ? JsonValue(false) : (m_newFactKind == 1 ? JsonValue(0.0) : JsonValue(std::string()));
                if (!m_newFactNote.empty()) o["note"] = m_newFactNote;
                list.emplace_back(std::move(o));
                m_newFact.clear();
                m_newFactNote.clear();
            }
            project.facts = JsonValue(std::move(list));
            facts.restart();
            facts.declare(JsonValue(JsonValue::Array{}));
            facts.declare(project.facts);
            facts.restart();
            changed = true;
        }
        return changed;
    }

    bool EditorApp::drawGameLevels()
    {
        game::GameProject& project = m_game->project;
        bool changed = m_ui.inputText("Name of the Game", project.name);
        i32 version = static_cast<i32>(project.version);
        if (m_ui.dragInt("Version", version, 0.05f, 1, 1000000)) { project.version = static_cast<u32>(version); changed = true; }
        m_ui.tooltip("Goes into every save. Scripts get it with gameLoaded(name, version) after listen(\"gameLoaded\").");
        changed = m_ui.checkbox("The Player May Save", project.playerSaves) || changed;
        m_ui.tooltip("Save page of the menu and the quick keys. Off: only scripts save.");
        changed = m_ui.inputText("Opens With", project.start) || changed;
        m_ui.tooltip("The scene the Studio opens with this project: Content/Scenes/Start.achscene");
        changed = m_ui.inputText("Written In", project.language) || changed;
        m_ui.tooltip("The language of the texts in this project: en, de, pt-BR. Others are made in the Languages tab.");
        m_ui.heading("Interface");  // T24.4
        changed = m_ui.inputText("HUD", project.hud) || changed;
        m_ui.tooltip("The file of Content/Interface that is open while the game runs. Empty: none.");
        changed = m_ui.inputText("Menu", project.menu) || changed;
        m_ui.tooltip("The file that Esc and the gamepad's Start open. In the Studio Esc ends play mode; use Start.");
        m_ui.heading("Levels of a Package");
        m_ui.textWrapped(std::format("The open scene is the first one: {}. Scripts change the level with loadLevel(\"Content/Scenes/Name.achscene\").", levelPath()), m_ui.style().textDim);
        for (usize i = 0; i < project.levels.size(); ++i)
        {
            m_ui.pushId(static_cast<u64>(i));
            if (m_ui.button("Remove")) { project.levels.erase(project.levels.begin() + static_cast<std::ptrdiff_t>(i)); changed = true; m_ui.popId(); break; }
            m_ui.sameLine(6);
            m_ui.text(project.levels[i]);
            m_ui.popId();
        }
        if (m_ui.button("Add the Open Scene"))
        {
            const std::string level = levelPath();
            if (m_scenePath.empty()) notify("Save the scene first");
            else if (std::find(project.levels.begin(), project.levels.end(), level) == project.levels.end()) { project.levels.push_back(level); changed = true; }
        }
        m_ui.heading("Add-ons");  // T26.14
        m_ui.textWrapped("Made after the game, each a file of its own with new levels and what they need. Scripts find them with addOns().", m_ui.style().textDim);
        for (usize i = 0; i < project.addOns.size(); ++i)
        {
            game::AddOn& a = project.addOns[i];
            m_ui.pushId(static_cast<u64>(i + 7000));
            changed = m_ui.inputText("Add-on", a.name) || changed;
            usize gone = a.levels.size();
            for (usize l = 0; l < a.levels.size(); ++l)
            {
                m_ui.pushId(static_cast<u64>(l));
                if (m_ui.button("Remove")) gone = l;
                m_ui.sameLine(6);
                m_ui.text(a.levels[l]);
                m_ui.popId();
            }
            if (gone < a.levels.size()) { a.levels.erase(a.levels.begin() + static_cast<std::ptrdiff_t>(gone)); changed = true; }
            if (m_ui.button("Add the Open Scene"))
            {
                const std::string level = levelPath();
                if (m_scenePath.empty()) notify("Save the scene first");
                else if (std::find(a.levels.begin(), a.levels.end(), level) == a.levels.end()) { a.levels.push_back(level); changed = true; }
            }
            m_ui.sameLine(6);
            if (m_ui.button("Make It...") && !a.name.empty() && !m_playing) makePart(a.name);
            m_ui.tooltip("Open the first level of the game first. Asks for the packaged game it is for, then for a folder.");
            m_ui.sameLine(6);
            const bool remove = m_ui.button("Remove Add-on");
            m_ui.popId();
            if (remove) { project.addOns.erase(project.addOns.begin() + static_cast<std::ptrdiff_t>(i)); changed = true; break; }
        }
        if (m_ui.button("New Add-on")) { project.addOns.push_back({ std::format("AddOn{}", project.addOns.size() + 1), {} }); changed = true; }
        m_ui.heading("Films before the First Level");  // T26.9
        for (usize i = 0; i < project.films.size(); ++i)
        {
            m_ui.pushId(static_cast<u64>(i + 5000));
            if (m_ui.button("Remove")) { project.films.erase(project.films.begin() + static_cast<std::ptrdiff_t>(i)); changed = true; m_ui.popId(); break; }
            m_ui.sameLine(6);
            changed = m_ui.inputText("Film", project.films[i]) || changed;
            m_ui.popId();
        }
        if (m_ui.button("Add a Film")) { project.films.push_back("Content/Films/Opening.mp4"); changed = true; }
        m_ui.tooltip("The packaged game plays them one after the other; a key skips one. H.264 in an .mp4 always works. Lines beside it: Opening.srt, Opening.de.srt.");
        m_ui.heading("Saves of the Studio");
        if (m_ui.button("Save Now", { 0, 0 }) && m_playing) m_game->requestSave(std::format("studio{}", std::time(nullptr) % 1000000), "Studio", ecs::kNullEntity);
        m_ui.tooltip("While playing");
        if (m_saveList.empty() || m_saveCount != m_game->saved() || m_editorFrame % 120 == 0) { m_saveList = game::listSaves(m_game->folder); m_saveCount = m_game->saved(); }
        for (const game::SaveInfo& s : m_saveList)
        {
            m_ui.pushId(s.slot);
            if (m_ui.button("Load") && m_playing) m_game->requestLoad(s.slot);
            m_ui.sameLine(6);
            const bool erase = m_ui.button("Delete");
            m_ui.sameLine(6);
            m_ui.text(std::format("{}: {}, {:.0f} min played, version {}{}{}", s.slot, s.level, s.playTime / 60.0, s.gameVersion, s.note.empty() ? "" : ", ", s.note));
            m_ui.popId();
            if (erase) { (void)game::eraseSave(m_game->folder, s.slot); m_saveList.clear(); break; }
        }
        return changed;
    }
}
