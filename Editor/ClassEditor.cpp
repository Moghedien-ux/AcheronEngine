// Acheron Studio — entity classes (T21.2): the class tree in the content browser, making classes, and the class stage.
//
// A class is edited as an instance of it standing in a small scene of its own. Outliner, inspector, gizmos, undo and Play work
// there as everywhere; saving writes what differs from the parent class.
#include "EditorApp.h"
#include <Acheron/Game/Texts.h>
#include <Acheron/Anim/AnimGraphAsset.h>
#include <Acheron/Anim/AnimRuntime.h>
#include <Acheron/Core/JsonWriter.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Script/ScriptLogic.h>
#include <Acheron/Story/Story.h>
#include <Acheron/UI/Interface.h>
#include <Acheron/World/CreatureGenerator.h>
#include <Acheron/World/LightPattern.h>
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <shellapi.h>

namespace acheron::editor
{
    using namespace world;
    using ui::Rect;
    using ui::rgba;
    using entity::ClassLibrary;
    using entity::Origin;

    namespace
    {
        constexpr const char* kClassFolder = "Content/Classes/";

        bool containsText(std::string_view hay, std::string_view needle)
        {
            return needle.empty() || std::search(hay.begin(), hay.end(), needle.begin(), needle.end(), [](char a, char b) {
                return std::tolower(static_cast<u8>(a)) == std::tolower(static_cast<u8>(b)); }) != hay.end();
        }

        std::string fileName(std::string name)
        {
            std::erase_if(name, [](char c) { return static_cast<u8>(c) < 32 || std::string_view("<>:\"/\\|?*").find(c) != std::string_view::npos; });
            while (!name.empty() && (name.back() == ' ' || name.back() == '.')) name.pop_back();
            while (!name.empty() && name.front() == ' ') name.erase(name.begin());
            return name;
        }

        bool writeText(const std::string& path, const std::string& text)
        {
            std::error_code ec;
            std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
            const std::string next = path + ".tmp";  // a crash while writing leaves the old file
            {
                std::ofstream f(next, std::ios::binary | std::ios::trunc);
                if (!f || !f.write(text.data(), static_cast<std::streamsize>(text.size()))) return false;
            }
            std::filesystem::rename(next, path, ec);
            return !ec;
        }
    }

    // ---- game code (T21.3) ------------------------------------------------------------------------------------------
    void EditorApp::reloadGameCode()
    {
        std::vector<std::string> changed;
        const bool module = m_module.poll(changed);
        const std::vector<std::string> scripts = m_scripts.pollHotReload(*m_assets);
        changed.insert(changed.end(), scripts.begin(), scripts.end());
        if (const auto reloadedGraphs = anim::pollAnimGraphHotReload(*m_assets); !reloadedGraphs.empty() && m_editorFrame > 0)
            notify(std::format("Reloaded animation graph {}", reloadedGraphs.front()));
        if (const u32 state = m_moduleBuild.load(); state > 1)
        {
            if (m_moduleBuildThread.joinable()) m_moduleBuildThread.join();
            m_moduleBuild = 0;
            notify(state == 2 ? "The C++ code is built" : "The C++ code does not build: see the console");
        }
        if (!module && changed.empty()) return;
        for (const std::string& logic : changed) m_assets->classLibrary().forgetLogic(logic);
        const u32 updated = m_assets->classLibrary().refresh(m_scene);
        if (m_editorFrame > 0) notify(std::format("Reloaded {}, {} entities updated", changed.size() == 1 ? changed[0] : std::format("{} scripts or C++ classes", changed.size()), updated));
    }

    void EditorApp::buildGameModule()
    {
        if (m_moduleBuild != 0) return;
        const std::string script = m_assets->contentRoot() + "Tools/build_game.bat";
        std::error_code ec;
        if (!std::filesystem::exists(script, ec)) { notify("Building C++ needs the engine's source folder"); return; }
        m_moduleBuild = 1;
        m_moduleBuildThread = std::jthread([this, path = std::filesystem::absolute(script, ec)] {
            i32 code = -1;
            if (FILE* p = _wpopen(std::format(L"\"\"{}\"\"", path.wstring()).c_str(), L"rt"))
            {
                char line[1024];
                while (std::fgets(line, sizeof(line), p))
                {
                    std::string text(line);
                    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
                    if (text.find("error") != std::string::npos) ACH_LOG_WARN("Module", "{}", text);
                    else if (!text.empty()) ACH_LOG_INFO("Module", "{}", text);
                }
                code = _pclose(p);
            }
            m_moduleBuild = code == 0 ? 2 : 3;
        });
    }

    void EditorApp::openTextFile(const std::string& path)
    {
        std::error_code ec;
        const std::filesystem::path file = std::filesystem::absolute(m_assets->contentRoot() + path, ec);
        if (reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", file.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) <= 32)
            (void)ShellExecuteW(nullptr, L"open", L"notepad.exe", (L"\"" + file.wstring() + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
    }

    std::string EditorApp::newLogicFile(const std::string& className, LogicFile kind)
    {
        const bool cpp = kind == LogicFile::Cpp, graph = kind == LogicFile::Graph;
        std::string name = fileName(className);
        if (cpp)
        {
            std::erase_if(name, [](char c) { return !std::isalnum(static_cast<u8>(c)) && c != '_'; });
            if (name.empty() || std::isdigit(static_cast<u8>(name[0]))) name = "Class" + name;
        }
        const std::string path = cpp ? "Game/" + name + ".cpp" : kClassFolder + name + std::string(graph ? script::kGraphExtension : (kind == LogicFile::Plan ? mind::kPlanExtension : script::kScriptExtension));
        const std::string disk = m_assets->contentRoot() + path;
        std::error_code ec;
        if (std::filesystem::exists(disk, ec)) notify(std::format("{} exists already and is used", path));
        else if (!writeText(disk, cpp ? entity::moduleTemplate(name) : (graph ? script::graphTemplate(name) : (kind == LogicFile::Plan ? mind::planTemplate(name) : script::scriptTemplate(name))))) { notify(std::format("Cannot write {}", disk)); return {}; }
        if (cpp) { buildGameModule(); return name; }
        (void)m_assets->resolve(path, reflect::AssetKind::Script);
        if (graph) openGraph(path);
        return path;
    }

    // ---- files ------------------------------------------------------------------------------------------------------
    void EditorApp::scanClasses()
    {
        std::error_code ec;
        // The Studio runs in the build folder; the project's content is next to it.
        const bool inBuild = std::filesystem::exists("../CMakeLists.txt", ec) && std::filesystem::exists("../Engine", ec);
        if (!m_options.project.empty()) m_assets->setContentRoot(std::filesystem::path(m_options.project).generic_string() + "/");  // T25.10
        else m_assets->setContentRoot(inBuild ? "../" : "");
        u32 count = 0;
        for (auto it = std::filesystem::recursive_directory_iterator(m_assets->contentRoot() + kClassFolder, ec); !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec))
        {
            const std::string disk = it->path().generic_string();
            if (script::isScriptPath(disk)) (void)m_assets->resolve(disk.substr(m_assets->contentRoot().size()), reflect::AssetKind::Script);
            if (it->path().extension() != ".achclass") continue;
            count += entity::loadClassFile(*m_assets, disk.substr(m_assets->contentRoot().size())) != 0;
        }
        if (count) ACH_LOG_INFO("Studio", "{} entity classes in {}", count, m_assets->contentRoot() + kClassFolder);
        for (auto it = std::filesystem::directory_iterator(m_assets->contentRoot() + content::kRigFolder, ec); !ec && it != std::filesystem::directory_iterator(); it.increment(ec))  // T23.3
            if (it->path().extension() == ".achrig") (void)content::loadRigFile(*m_assets, it->path().generic_string().substr(m_assets->contentRoot().size()));
        ec.clear();
        for (auto it = std::filesystem::directory_iterator(m_assets->contentRoot() + content::kGarmentFolder, ec); !ec && it != std::filesystem::directory_iterator(); it.increment(ec))  // T23.2
            if (it->path().extension() == ".achgarment") (void)content::loadGarmentFile(*m_assets, it->path().generic_string().substr(m_assets->contentRoot().size()));
        ec.clear();
        for (auto it = std::filesystem::directory_iterator(m_assets->contentRoot() + "Content/Effects", ec); !ec && it != std::filesystem::directory_iterator(); it.increment(ec))  // T25.5
            if (it->path().extension() == vfx::kEffectExtension) (void)vfx::loadEffectFile(*m_assets, it->path().generic_string().substr(m_assets->contentRoot().size()));
        ec.clear();
        if (const audio::FoundSounds n = audio::scanSounds(*m_assets); n.clips + n.sounds > 0) ACH_LOG_INFO("Studio", "{} sound files and {} sounds in Content/Audio", n.clips, n.sounds);  // T25.6
        if (const u32 n = world::scanSprites(*m_assets)) ACH_LOG_INFO("Studio", "{} sprite sheets in Content/Sprites", n);  // T25.7
        if (const u32 n = world::scanWeather(*m_assets)) ACH_LOG_INFO("Studio", "{} kinds of weather in Content/Weather", n);  // T26.1
        if (const u32 n = world::scanLights(*m_assets)) ACH_LOG_INFO("Studio", "{} pictures and profiles for lights in Content/Lights", n);
        // T22.1: scan project .achanim clips & T22.4 .achanimgraph assets in Content/Animations/
        u32 animCount = 0;
        u32 animGraphCount = 0;
        for (auto it = std::filesystem::recursive_directory_iterator(m_assets->contentRoot() + "Content/Animations", ec);
             !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec))
        {
            const std::string disk = it->path().generic_string();
            const std::string rel  = disk.substr(m_assets->contentRoot().size());
            if (it->path().extension() == ".achanim")
                animCount += anim::loadAnimClipFile(*m_assets, rel) != 0;
            else if (it->path().extension() == anim::kAnimGraphExtension)
                animGraphCount += anim::loadAnimGraphFile(*m_assets, rel) != 0;
        }
        (void)anim::ensureHeroLocomotionGraph(*m_assets);
        (void)anim::ensureMannequinLocomotionGraph(*m_assets);
        if (animCount || animGraphCount) ACH_LOG_INFO("Studio", "{} animation clips and {} animation graphs in {}Content/Animations", animCount, animGraphCount, m_assets->contentRoot());
        const u32 interfaces = achui::scanInterfaceFolder(*m_assets);  // T24.4
        if (interfaces) ACH_LOG_INFO("Studio", "{} interface assets in Content/Interface", interfaces);
        if (const u32 languages = game::scanLanguages(*m_assets)) ACH_LOG_INFO("Studio", "{} languages in Content/Languages", languages);  // T25.10
        if (const u32 stories = story::scanStoryFolder(*m_assets)) ACH_LOG_INFO("Studio", "{} quests and cutscenes in Content/Stories", stories);  // T24.3
    }

    u64 EditorApp::createClass(const std::string& wanted, u64 parent, std::string json)
    {
        const std::string name = fileName(wanted);
        if (name.empty()) { notify("A class needs a name"); return 0; }
        const std::string path = kClassFolder + name + ".achclass";
        const std::string disk = m_assets->contentRoot() + path;
        std::error_code ec;
        if (m_assets->entityClass(content::AssetDatabase::idFromPath(path)) || std::filesystem::exists(disk, ec))
        {
            notify(std::format("There is a class '{}' already", name));
            return 0;
        }
        if (json.empty())
        {
            JsonValue::Object doc;
            doc["format"]  = "AcheronClass";
            doc["version"] = 1;
            doc["name"]    = name;
            if (parent) doc["parent"] = m_assets->pathOf(parent);
            json = json::write(JsonValue(std::move(doc)), true);
        }
        if (!writeText(disk, json))
        {
            notify(std::format("Cannot write {}", disk));
            return 0;
        }
        content::ClassAsset c{};
        c.name     = name;
        c.filePath = disk;
        c.json     = std::move(json);
        ACH_LOG_INFO("Studio", "New class {}", disk);
        return m_assets->addClass(path, std::move(c));
    }

    EntityId EditorApp::spawnPlayer(const DVec3& position, f32 yawDegrees, bool cape)
    {
        const u64 id = m_assets->resolve(std::string(kClassFolder) + "Library/Player.achclass", reflect::AssetKind::Class);
        const EntityId e = id ? m_assets->classLibrary().spawn(m_scene, id, position, Quat::fromEulerDegrees({ 0.0f, yawDegrees, 0.0f })) : ecs::kNullEntity;
        if (!m_scene.isValid(e)) return world::spawnHero(m_scene, *m_assets, position, yawDegrees, cape);  // a Studio without its content folder
        m_scene.registry().get<CharacterControllerComponent>(e).yaw = yawDegrees * kDegToRad;
        if (const EntityId c = entity::ClassLibrary::part(m_scene, e, "Creature Cape"); !cape && m_scene.isValid(c)) m_scene.destroyEntity(c);
        world::loadReferencedCreature(m_scene, *m_assets);
        return e;
    }

    void EditorApp::placeClass(u64 classId, const DVec3& position)
    {
        beginEdit("Place Class");
        const EntityId e = m_assets->classLibrary().spawn(m_scene, classId, position);
        if (!m_scene.isValid(e))
        {
            notify(std::format("'{}' cannot be placed", m_assets->nameOf(classId)));
            return;
        }
        m_scene.updateTransforms();
        select(e);
    }

    void EditorApp::makeClassFromEntity(EntityId e, const std::string& name)
    {
        if (!m_scene.isValid(e)) return;
        const u64 id = createClass(name, 0, m_assets->classLibrary().describe(m_scene, e, fileName(name)));
        if (!id) return;
        const auto cls = m_assets->classLibrary().find(id);
        if (!cls) return;
        // The entity becomes an instance in the same place.
        beginEdit("Make Class");
        const EntityId parent = m_scene.parentOf(e);
        const TransformComponent t = m_scene.transform(e);
        const u64 uuid = m_scene.uuid(e);
        const std::string label = m_scene.name(e);
        m_scene.destroyEntity(e);
        const EntityId instance = m_assets->classLibrary().spawn(m_scene, id, t.position, Quat::identity(), parent, uuid);
        m_scene.transform(instance).rotation = t.rotation;
        m_scene.name(instance) = label;
        m_scene.updateTransforms();
        select(instance);
        notify(std::format("Made class '{}'", cls->name));
    }

    // ---- the stage --------------------------------------------------------------------------------------------------
    void EditorApp::createStarterScene()
    {
        const EntityId env = m_scene.createEntity("Environment");
        m_scene.registry().emplace<EnvironmentComponent>(env);
        createLight(LightType::Directional);
        const EntityId ground = createPrimitive("Ground", m_assets->plane, m_assets->resolve("builtin://material/Prototype Grid", reflect::AssetKind::Material));
        m_scene.transform(ground).scale = { 40.0f, 1.0f, 40.0f };
        auto& gc = m_scene.registry().emplace<ColliderComponent>(ground);
        gc.shape       = ColliderShape::Box;
        gc.halfExtents = { 0.5f, 0.25f, 0.5f };
        gc.offset      = { 0.0f, -0.25f, 0.0f };
    }

    void EditorApp::openClass(u64 classId)
    {
        if (m_playing) stop();
        if (m_stage && m_stage->draft.classId == classId) return;
        if (m_stage) { closeClass(true); if (m_stage) return; }
        if (!m_assets->classLibrary().find(classId))
        {
            notify(std::format("'{}' cannot be edited: see the console", m_assets->nameOf(classId)));
            return;
        }
        if (m_transactionOpen)
        {
            m_transactionOpen = false;
            m_clean = takeSnapshot("");
        }
        auto stage = std::make_unique<ClassStage>();
        stage->selection = m_scene.isValid(m_selected) ? m_scene.uuid(m_selected) : 0;
        stage->scenePath = std::exchange(m_scenePath, {});
        stage->dirty     = std::exchange(m_dirty, false);
        stage->clean     = std::move(m_clean);
        stage->undo.swap(m_undo);
        stage->redo.swap(m_redo);
        for (usize i = 0; i < m_viewports.size(); ++i) stage->cameras[i] = m_viewports[i].camera;
        dropCutPreview();  // T24.3
        stage->scene.setMeshes([this](u64 id) { return m_assets->mesh(id); });  // T25.1
        std::swap(m_scene, stage->scene);

        createStarterScene();
        for (const EntityId e : m_scene.roots()) stage->furniture.push_back(m_scene.uuid(e));
        const EntityId root = entity::ClassDraft::open(*m_assets, m_scene, classId, stage->draft);
        m_stage = std::move(stage);
        m_eulerCache.clear();
        m_dragEntity = ecs::kNullEntity;
        m_scene.updateTransforms();
        select(root);
        m_bottomTab     = 0;
        m_contentFilter = kClassFilter;

        // Look at all of it.
        AABB box{ Vec3{ -0.5f, 0.0f, -0.5f }, Vec3{ 0.5f, 1.0f, 0.5f } };
        const auto grow = [&](auto&& self, EntityId e) -> void {
            if (const auto* mr = m_scene.registry().tryGet<MeshRendererComponent>(e))
                if (const content::MeshAsset* mesh = m_assets->mesh(mr->mesh.id))
                {
                    const AABB b = mesh->bounds.transformed(m_scene.transform(e).world);
                    for (int a = 0; a < 3; ++a) { box.min[a] = (std::min)(box.min[a], b.min[a]); box.max[a] = (std::max)(box.max[a], b.max[a]); }
                }
            for (const EntityId c : m_scene.childrenOf(e)) self(self, c);
        };
        grow(grow, root);
        for (ViewportPane& vp : m_viewports)
        {
            vp.camera.yaw        = -0.5f;
            vp.camera.pitch      = -0.25f;
            vp.camera.orbitPivot = box.center();
            vp.camera.position   = DVec3(box.center()) - DVec3(vp.camera.forward() * ((std::max)(box.extents().length(), 0.5f) * 2.4f));
            vp.cameraCut         = true;
        }
        m_clean = takeSnapshot("");
        notify(std::format("Editing class '{}'", m_stage->draft.name));
    }

    bool EditorApp::saveClass()
    {
        if (!m_stage) return false;
        if (m_playing) stop();
        const entity::ClassDraft& draft = m_stage->draft;
        content::ClassAsset* asset = m_assets->entityClass(draft.classId);
        if (!asset || !m_scene.isValid(draft.root(m_scene))) return false;
        bool inside = false;
        m_scene.registry().each<entity::ClassInstanceComponent>([&](EntityId, const entity::ClassInstanceComponent& i) {
            inside |= i.resolved && std::binary_search(i.resolved->madeOf.begin(), i.resolved->madeOf.end(), draft.classId); });
        if (inside)
        {
            notify(std::format("Not saved: '{}' contains itself", draft.name));
            return false;
        }
        const std::string text = draft.text(*m_assets, m_scene);
        if (asset->filePath.empty()) asset->filePath = m_assets->contentRoot() + asset->path;
        if (!writeText(asset->filePath, text))
        {
            notify(std::format("Cannot write {}", asset->filePath));
            return false;
        }
        m_assets->classLibrary().setClassJson(draft.classId, text);
        m_dirty = false;
        notify(std::format("Saved class '{}'", draft.name));
        ACH_LOG_INFO("Studio", "Saved class {}", asset->filePath);
        return true;
    }

    void EditorApp::closeClass(bool save)
    {
        if (!m_stage) return;
        if (m_playing) stop();
        if (save && m_dirty && !saveClass()) return;  // stays open: nothing is lost
        const std::unique_ptr<ClassStage> stage = std::move(m_stage);
        dropCutPreview();  // T24.3
        std::swap(m_scene, stage->scene);
        stage->draft.close(*m_assets);
        m_scenePath = std::move(stage->scenePath);
        m_dirty     = stage->dirty;
        m_undo.swap(stage->undo);
        m_redo.swap(stage->redo);
        for (usize i = 0; i < m_viewports.size(); ++i)
        {
            m_viewports[i].camera    = stage->cameras[i];
            m_viewports[i].cameraCut = true;
        }
        m_transactionOpen = false;
        m_gizmoDragAxis   = -1;
        m_eulerCache.clear();
        m_dragEntity = ecs::kNullEntity;
        const u32 updated = m_assets->classLibrary().refresh(m_scene);
        m_scene.updateTransforms();
        const EntityId selected = stage->selection ? m_scene.findByUuid(stage->selection) : ecs::kNullEntity;
        m_selected = m_scene.isValid(selected) ? selected : ecs::kNullEntity;
        m_clean    = takeSnapshot("");
        if (updated) notify(std::format("{} instances updated", updated));
    }

    // New entities on the stage belong to the class, wherever a menu puts them.
    void EditorApp::adoptStageEntities()
    {
        if (!m_stage || m_playing) return;
        const EntityId root = m_stage->draft.root(m_scene);
        if (!m_scene.isValid(root)) return;
        for (const EntityId e : m_scene.roots())
        {
            if (e == root || std::find(m_stage->furniture.begin(), m_stage->furniture.end(), m_scene.uuid(e)) != m_stage->furniture.end()) continue;
            m_scene.setParent(e, root, true);
        }
    }

    // ---- the inspector ----------------------------------------------------------------------------------------------
    // A field with a bar in front when it differs from the class: orange = changed (click: back to the class), green = only here.
    bool EditorApp::drawTrackedField(const reflect::TypeInfo& type, const reflect::FieldInfo& f, void* data, u64 owner)
    {
        const f32 x = m_ui.cursor().x, y = m_ui.cursor().y;
        bool changed = drawField(f, data, owner);
        if (f.hidden || !m_scene.registry().has<entity::ClassInstanceComponent>(m_selected)) return changed;
        const Origin origin = ClassLibrary::origin(m_scene, m_selected, type, f);
        if (origin != Origin::Changed && origin != Origin::Own) return changed;
        const f32 s = m_ui.style().scale;
        const Rect bar{ x - 5.0f * s, y, 3.0f * s, m_ui.lastItem().rect.bottom() - y };
        const Rect hit{ x - 7.0f * s, y, 9.0f * s, bar.h };
        const bool hovered = origin == Origin::Changed && m_ui.isHovering(hit);
        m_ui.draw().rectFilled(hovered ? hit : bar, origin == Origin::Changed ? m_ui.style().accent : rgba(96, 176, 96));
        bool reset = hovered && m_window->input().mousePressed[0];
        if (origin == Origin::Changed)
        {
            m_ui.pushId(f.name);
            if (m_ui.beginContextPopup("##resetField"))
            {
                reset |= m_ui.menuItem("Reset to Class Value");
                m_ui.endPopup();
            }
            m_ui.popId();
        }
        if (reset)
        {
            ClassLibrary::resetField(m_scene, m_selected, type, f);
            m_eulerCache.clear();
            changed = true;
        }
        return changed;
    }

    void EditorApp::drawClassSection()
    {
        auto* instance = m_scene.registry().tryGet<entity::ClassInstanceComponent>(m_selected);
        if (!instance) return;
        const bool isStageRoot = m_stage && m_selected == m_stage->draft.root(m_scene);
        if (instance->resolved)
        {
            const std::shared_ptr<const entity::EntityClass> cls = instance->resolved;  // edits below may replace it
            if (m_ui.collapsingHeader(cls->name + " (Class)##classInstance", true))
            {
                bool changed = false;
                for (const reflect::FieldInfo& f : cls->properties->fields)
                    changed |= drawTrackedField(*cls->properties, f, instance->values.data(), m_scene.uuid(m_selected));
                if (changed) beginEdit("Edit Class Property");
                if (cls->properties->fields.empty()) m_ui.textDim("No properties");
                if (!isStageRoot && !cls->path.starts_with(entity::kDraftPrefix) && m_ui.button("Edit Class", { m_ui.availableWidth(), 0 })) m_openClassNext = cls->id;
            }
            if (isStageRoot) drawClassHead();
        }
        else if (!instance->missing.isNull()) m_ui.textDim(std::format("Class not found: {}", instance->missing["class"].asString()));
        else if (ClassLibrary::templateOf(m_scene, m_selected)) m_ui.textDim(std::format("Part of a class: {}", instance->node));
        m_ui.spacing();
    }

    // Settings and own properties of the class on the stage.
    void EditorApp::drawClassHead()
    {
        entity::ClassDraft& draft = m_stage->draft;
        draft.syncParts(*m_assets, m_scene);
        const auto cls = m_assets->classLibrary().find(draft.draftId);
        if (!cls) return;
        JsonValue::Object head = draft.head(*m_assets);
        bool edited = false;

        if (m_ui.collapsingHeader("Class Settings##classSettings", true))
        {
            m_ui.textDim(std::format("Parent: {}", cls->parent ? cls->parent->name : "(none)"));
            bool isAbstract = cls->isAbstract;
            if (m_ui.checkbox("Abstract", isAbstract)) { head["abstract"] = isAbstract; edited = true; }
            m_ui.tooltip("Only a base for other classes; cannot be placed.");
            entity::ClassSettings settings = cls->settings;
            JsonValue::Object changes = head["settings"].asObject();
            for (const reflect::FieldInfo& f : entity::classSettingsType().fields)
            {
                bool changed = false;
                if (f.name == "logic")
                {
                    // Its own; that of the parent classes runs below it.
                    const auto ownLogic = changes.find("logic");
                    const std::string own = ownLogic == changes.end() ? std::string() : ownLogic->second.asString();
                    std::vector<std::string> names{ "(none)" };
                    for (const std::string& n : entity::LogicRegistry::instance().names()) names.push_back(n);
                    for (const u64 id : m_assets->scripts())
                        if (const content::ScriptAsset* s = m_assets->script(id); s && script::isScriptPath(s->path)) names.push_back(s->path);
                    if (!own.empty() && std::find(names.begin(), names.end(), own) == names.end()) names.push_back(own);
                    i32 current = own.empty() ? 0 : static_cast<i32>(std::find(names.begin(), names.end(), own) - names.begin());
                    std::vector<std::string> labels = names;
                    for (std::string& l : labels) if (script::isScriptPath(l)) l = l.substr(l.rfind('/') + 1);
                    for (usize i = 1; i < labels.size(); ++i)
                        if (std::count(labels.begin(), labels.end(), labels[i]) > 1) labels[i] = names[i];  // the same file name in two folders
                    if (m_ui.combo("Logic", current, labels))
                    {
                        settings.logic = current == 0 ? std::string() : names[static_cast<usize>(current)];
                        changed = true;
                    }
                    m_ui.tooltip("What instances of this class do, on top of what their parent class does.");
                    const f32 half = (m_ui.availableWidth() - 6.0f) * 0.5f;
                    if (own.empty())
                    {
                        std::string made;
                        if (m_ui.button("New Graph", { m_ui.availableWidth(), 0 })) made = newLogicFile(draft.name, LogicFile::Graph);
                        m_ui.tooltip("Nodes instead of text; runs as the same bytecode as a script.");
                        if (m_ui.button("New Script", { half, 0 })) made = newLogicFile(draft.name, LogicFile::Script);
                        m_ui.tooltip("A text file next to the class; changes take effect while the game runs.");
                        m_ui.sameLine(6);
                        if (m_ui.button("New C++ Class", { half, 0 })) made = newLogicFile(draft.name, LogicFile::Cpp);
                        m_ui.tooltip("A file in Game/, built into GameModule.dll and reloaded while the editor runs.");
                        if (!made.empty()) { settings.logic = made; changed = true; }
                    }
                    else
                    {
                        const bool isScript = script::isScriptPath(own);
                        if (own.ends_with(script::kGraphExtension)) { if (m_ui.button("Open Graph", { half, 0 })) openGraph(own); }
                        else if (m_ui.button("Open Code", { half, 0 }))
                            openTextFile(isScript ? own : "Game/" + own + ".cpp");
                        if (!isScript)
                        {
                            m_ui.sameLine(6);
                            if (m_ui.button(m_moduleBuild == 1 ? "Building...##cpp" : "Build C++##cpp", { half, 0 })) buildGameModule();
                            m_ui.tooltip("Builds Game/ and reloads it; entities keep their state.");
                        }
                    }
                    if (std::string error; std::any_of(cls->logic.begin(), cls->logic.end(), script::isScriptPath) && !script::compileClass(*m_assets, *cls, error))
                        m_ui.textWrapped(error.substr(error.rfind('/', error.find(": ")) + 1), rgba(240, 130, 90));
                }
                else changed = drawField(f, &settings, draft.classId);
                if (changed)
                {
                    changes[f.name] = reflect::valueToJson(f, reinterpret_cast<const u8*>(&settings) + f.offset, &m_assets->resolver());
                    edited = true;
                }
            }
            if (edited) head["settings"] = JsonValue(std::move(changes));
        }

        bool propertiesEdited = false;
        JsonValue::Array properties = head["properties"].asArray();
        if (m_ui.collapsingHeader("Properties of this Class##classProperties", true))
        {
            static const std::vector<std::string> types{ "Bool", "Int", "Float", "Vec3", "Color", "Rotation", "Position", "String", "Enum", "Asset", "Entity" };
            static const std::vector<std::string> kinds{ "Mesh", "Material", "Texture", "Skeleton", "AnimClip", "Audio", "Script", "Prefab", "Class" };
            const auto indexOf = [](const std::vector<std::string>& v, const std::string& s) {
                const auto it = std::find(v.begin(), v.end(), s);
                return it == v.end() ? 0 : static_cast<i32>(it - v.begin()); };
            usize gone = properties.size();
            for (usize i = 0; i < properties.size(); ++i)
            {
                JsonValue::Object p = properties[i].asObject();
                bool changed = false, clicked = false;
                m_ui.pushId(static_cast<u64>(i) + 1);
                if (m_ui.treeNode(p["name"].asString(), m_ui.id("##property"), false, false, clicked, false, ui::Icon::Folder))
                {
                    std::string name = p["name"].asString();
                    if (m_ui.inputText("Name", name) && name != p["name"].asString())
                    {
                        const bool taken = cls->properties->field(name) != nullptr;
                        if (name.empty() || taken) notify(taken ? std::format("There is a property '{}' already", name) : std::string("A property needs a name"));
                        else { p["name"] = name; changed = true; }
                    }
                    i32 type = indexOf(types, p["type"].asString());
                    if (m_ui.combo("Type", type, types))
                    {
                        p["type"] = types[static_cast<usize>(type)];
                        for (const char* k : { "default", "min", "max", "enum", "asset" }) p.erase(k);
                        if (types[static_cast<usize>(type)] == "Enum") p["enum"] = JsonValue(JsonValue::Array{ JsonValue("One"), JsonValue("Two") });
                        if (types[static_cast<usize>(type)] == "Asset") p["asset"] = "Mesh";
                        changed = true;
                    }
                    const std::string typeName = p["type"].asString();
                    bool array = p["array"].asBool();
                    if (m_ui.checkbox("List", array)) { p["array"] = array; p.erase("default"); changed = true; }
                    m_ui.tooltip("Any number of values.");
                    if (typeName == "Enum")
                    {
                        std::string names;
                        for (const JsonValue& n : p["enum"].asArray()) names += (names.empty() ? "" : ", ") + n.asString();
                        if (m_ui.inputText("Choices", names))
                        {
                            JsonValue::Array out;
                            for (usize a = 0; a <= names.size();)
                            {
                                const usize b = (std::min)(names.find(',', a), names.size());
                                std::string n = names.substr(a, b - a);
                                n.erase(0, n.find_first_not_of(' '));
                                n.erase(n.find_last_not_of(' ') + 1);
                                if (!n.empty()) out.push_back(JsonValue(std::move(n)));
                                a = b + 1;
                            }
                            if (!out.empty()) { p["enum"] = JsonValue(std::move(out)); changed = true; }
                        }
                        m_ui.tooltip("Names with commas between them.");
                    }
                    if (typeName == "Asset")
                    {
                        i32 kind = indexOf(kinds, p["asset"].asString());
                        if (m_ui.combo("Kind", kind, kinds)) { p["asset"] = kinds[static_cast<usize>(kind)]; p.erase("default"); changed = true; }
                    }
                    if (typeName == "Int" || typeName == "Float")
                    {
                        f32 lo = p["min"].asFloat(), hi = p["max"].asFloat();
                        if (m_ui.dragFloat("Least", lo)) { p["min"] = lo; changed = true; }
                        if (m_ui.dragFloat("Most", hi)) { p["max"] = hi; changed = true; }
                        m_ui.tooltip("Least and most both 0: no limits.");
                    }
                    std::string label = p["label"].asString(), tip = p["tooltip"].asString();
                    if (m_ui.inputText("Label", label)) { p["label"] = label; if (label.empty()) p.erase("label"); changed = true; }
                    if (m_ui.inputText("Tooltip", tip)) { p["tooltip"] = tip; if (tip.empty()) p.erase("tooltip"); changed = true; }
                    if (m_ui.button("Remove Property")) gone = i;
                    m_ui.treePop();
                }
                m_ui.popId();
                if (changed) { properties[i] = JsonValue(std::move(p)); propertiesEdited = true; }
            }
            if (gone < properties.size()) { properties.erase(properties.begin() + static_cast<std::ptrdiff_t>(gone)); propertiesEdited = true; }
            if (m_ui.button("Add Property", { m_ui.availableWidth(), 0 }))
            {
                std::string name = "property";
                for (u32 n = 2; cls->properties->field(name); ++n) name = std::format("property{}", n);
                JsonValue::Object p;
                p["name"] = name;
                p["type"] = "Float";
                properties.push_back(JsonValue(std::move(p)));
                propertiesEdited = true;
            }
            m_ui.textDim("Their values above are the class's defaults.");
        }
        if (!edited && !propertiesEdited) return;
        beginEdit("Edit Class");
        if (propertiesEdited)
        {
            // The defaults are the values the instance has now; fields that were changed above keep what they were given.
            draft.bake(*m_assets, m_scene);
            const JsonValue::Object baked = draft.head(*m_assets);
            const auto now = baked.find("properties");
            for (JsonValue& p : properties)
            {
                if (now == baked.end()) break;
                for (const JsonValue& b : now->second.asArray())
                {
                    if (b["name"].asString() != p["name"].asString() || b["type"].asString() != p["type"].asString() || b["array"].asBool() != p["array"].asBool() ||
                        !b.contains("default") || b["asset"].asString() != p["asset"].asString()) continue;
                    JsonValue::Object o = p.asObject();
                    o["default"] = b["default"];
                    p = JsonValue(std::move(o));
                }
            }
            head["properties"] = JsonValue(std::move(properties));
        }
        draft.setHead(*m_assets, m_scene, std::move(head));
    }

    void EditorApp::drawStageBar()
    {
        const f32 s = m_ui.style().scale;
        m_ui.sameLine(10);
        if (m_ui.button("Save Class", { 92 * s, 0 })) (void)saveClass();
        m_ui.tooltip("Write the class file (Ctrl+S)");
        m_ui.sameLine(2);
        if (m_ui.button("Done##class", { 58 * s, 0 })) m_closeClassNext = 1;
        m_ui.tooltip("Save and go back to the scene");
        m_ui.sameLine(2);
        if (m_ui.button("Discard##class", { 70 * s, 0 })) m_closeClassNext = 2;
        m_ui.tooltip("Go back to the scene without saving");
    }

    // ---- the class tree ---------------------------------------------------------------------------------------------
    void EditorApp::askClassName(u64 parent, u64 fromEntity, std::string name)
    {
        m_newClass = { parent, fromEntity, std::move(name), true };
        m_bottomTab     = 0;
        m_contentFilter = kClassFilter;
    }

    void EditorApp::drawClassTree()
    {
        const f32 s = m_ui.style().scale;
        if (m_ui.button("New Class", { 110 * s, 0 })) askClassName(0, 0, "NewClass");
        m_ui.tooltip("A class describes a kind of thing: parts, values, properties and what it does.");
        if (m_newClass.open) { m_ui.openPopup("##newClass"); m_newClass.open = false; }
        if (m_ui.beginPopup("##newClass", 300 * s))
        {
            m_ui.textDim(m_newClass.fromEntity ? std::string("New class from the entity") :
                         (m_newClass.parent ? std::format("New class, child of {}", m_assets->nameOf(m_newClass.parent)) : std::string("New class")));
            (void)m_ui.inputText("##newClassName", m_newClass.name, true);
            if (m_ui.button("Create", { 90 * s, 0 }))
            {
                if (m_newClass.fromEntity) makeClassFromEntity(m_scene.findByUuid(m_newClass.fromEntity), m_newClass.name);
                else if (const u64 id = createClass(m_newClass.name, m_newClass.parent, {}); id != 0)
                {
                    m_selectedAsset = id;
                    m_openClassNext = id;
                }
                m_ui.closeCurrentPopup();
            }
            m_ui.endPopup();
        }

        ClassLibrary& lib = m_assets->classLibrary();
        std::unordered_map<u64, std::vector<u64>> children;
        const std::vector<u64> all = m_assets->entityClasses();
        for (const u64 id : all)
        {
            const auto cls = lib.find(id);
            const bool search = !m_contentSearch.empty();
            if (search && !containsText(m_assets->nameOf(id), m_contentSearch)) continue;
            children[cls && cls->parent && !search ? cls->parent->id : 0].push_back(id);
        }
        for (auto& [id, list] : children) std::sort(list.begin(), list.end(), [&](u64 a, u64 b) { return m_assets->nameOf(a) < m_assets->nameOf(b); });

        m_ui.beginChild("##classes", { 0, 0 }, false);
        const platform::InputState& in = m_window->input();
        const auto draw = [&](auto&& self, u64 id) -> void {
            const auto cls = lib.find(id);
            const auto it  = children.find(id);
            bool clicked = false;
            m_ui.pushId(id);
            const std::string label = m_assets->nameOf(id) + (cls ? (cls->isAbstract ? "   (abstract)" : "") : "   (cannot be used, see the console)");
            const bool open = m_ui.treeNode(label, static_cast<u32>(id ^ (id >> 32)) | 1u, id == m_selectedAsset, it == children.end(), clicked, true, ui::Icon::Cube);
            const ui::ItemState row = m_ui.lastItem();
            if (row.hovered && in.mousePressed[0])
            {
                m_selectedAsset = id;
                m_dragAsset     = cls && !cls->isAbstract ? id : 0;
            }
            if (row.doubleClicked) m_openClassNext = id;
            if (m_ui.beginContextPopup("##classMenu"))
            {
                m_selectedAsset = id;
                if (m_ui.menuItem("Edit")) m_openClassNext = id;
                if (m_ui.menuItem("New Child Class")) askClassName(id, 0, m_assets->nameOf(id) + "Child");
                if (m_ui.menuItem("Place in Scene", {}, false, cls && !cls->isAbstract))
                    placeClass(id, m_viewports[0].camera.position + m_viewports[0].camera.forward() * 6.0f);
                m_ui.endPopup();
            }
            if (open)
            {
                for (const u64 c : it->second) self(self, c);
                m_ui.treePop();
            }
            m_ui.popId();
        };
        if (const auto top = children.find(0); top != children.end()) for (const u64 id : top->second) draw(draw, id);
        else m_ui.textDim(all.empty() ? "No classes yet. New Class starts one; right-click an entity in the Outliner to make one from it." : "No classes match.");
        m_ui.endChild();
    }

    void EditorApp::drawClassMenuItems(EntityId e)
    {
        const auto* instance = m_scene.registry().tryGet<entity::ClassInstanceComponent>(e);
        const bool isRoot = m_stage && e == m_stage->draft.root(m_scene);
        if (isRoot) return;
        if (m_ui.menuItem("Make Class...")) askClassName(0, m_scene.uuid(e), m_scene.name(e));
        if (!instance || !instance->resolved) return;
        if (m_ui.menuItem("Edit Class")) m_openClassNext = instance->resolved->id;
        if (ClassLibrary::templateOf(m_scene, e) == &instance->resolved->root)
        {
            if (m_ui.menuItem("Unlink from Class"))
            {
                beginEdit("Unlink from Class");
                ClassLibrary::unlink(m_scene, e);
                notify("Plain entities now");
            }
        }
    }

    // From an entity to a class with a child class, edited, undone, saved and placed: what a designer does, without the mouse.
    void EditorApp::checkClassEditor(const std::function<void(bool, const char*)>& check)
    {
        const std::string base = "SelfTest Door", child = "SelfTest Gate";
        const std::string folder = m_assets->contentRoot() + kClassFolder;
        const auto commit = [&] { m_transactionOpen = false; m_clean = takeSnapshot(""); };
        const auto removeFiles = [&] {
            std::error_code ec;
            for (const std::string& n : { base, child }) std::filesystem::remove(folder + n + ".achclass", ec);
        };
        removeFiles();
        const usize before = m_scene.entityCount();
        const EntityId frame = createPrimitive("Frame", m_assets->cube, 0);
        const EntityId panel = createPrimitive("Panel", m_assets->cube, 0, frame);
        m_scene.transform(frame).position = { 7.0, 0.0, 3.0 };
        m_scene.transform(panel).scale = { 1.0f, 2.0f, 0.1f };
        makeClassFromEntity(frame, base);
        commit();
        const EntityId door = m_selected;
        const u64 baseId = content::AssetDatabase::idFromPath(kClassFolder + base + ".achclass");
        const auto* made = m_scene.registry().tryGet<entity::ClassInstanceComponent>(door);
        check(made && made->resolved && made->resolved->id == baseId && m_scene.transform(door).position.x == 7.0 && m_scene.childrenOf(door).size() == 1 &&
              m_scene.uuid(door) != 0 && std::filesystem::exists(folder + base + ".achclass"), "T21.2: a class from an entity, which becomes an instance");

        const u64 childId = createClass(child, baseId, {});
        placeClass(childId, { 9.0, 0.0, 3.0 });
        commit();
        const EntityId gate = m_selected;
        const bool dirty = m_dirty;
        openClass(baseId);
        const EntityId root = m_stage ? m_stage->draft.root(m_scene) : ecs::kNullEntity;
        const bool open = m_scene.isValid(root) && m_scene.entityCount() == 5;
        if (open)
        {
            m_scene.transform(m_scene.childrenOf(root)[0]).scale.y = 3.0f;
            beginEdit("Edit");
            commit();
            select(createPrimitive("Knob", m_assets->sphere, 0));  // lands beside the class and is adopted
            beginEdit("Create");
            adoptStageEntities();
            commit();
            JsonValue::Object head = m_stage->draft.head(*m_assets);
            head["properties"] = JsonValue::parse(R"([ { "name": "openAngle", "type": "Float", "default": 80 } ])").value();
            beginEdit("Edit Class");
            m_stage->draft.setHead(*m_assets, m_scene, std::move(head));
            commit();
            undo();
            const bool undone = m_stage->draft.head(*m_assets).contains("properties");
            redo();
            const EntityId again = m_stage->draft.root(m_scene);
            m_stage->draft.syncParts(*m_assets, m_scene);
            const auto draftClass = m_assets->classLibrary().find(m_stage->draft.draftId);
            check(draftClass && std::count(draftClass->draftParts.begin(), draftClass->draftParts.end(), "Knob") == 1 && m_scene.isValid(entity::ClassLibrary::part(m_scene, again, "Knob")),
                  "T21.3: scripts of a class being edited know a part that was just added");
            check(!undone && m_scene.isValid(again) && m_scene.childrenOf(again).size() == 2 && m_scene.registry().get<entity::ClassInstanceComponent>(again).values.find<f32>("openAngle"),
                  "T21.2: the stage: new part, new property, undo and redo");
        }
        closeClass(true);
        auto* gateInstance = m_scene.registry().tryGet<entity::ClassInstanceComponent>(gate);
        const f32* angle = gateInstance ? gateInstance->values.find<f32>("openAngle") : nullptr;
        check(open && !m_stage && m_dirty == dirty && m_scene.childrenOf(door).size() == 2 && m_scene.childrenOf(gate).size() == 2 &&
              m_scene.transform(m_scene.childrenOf(gate)[0]).scale.y == 3.0f && angle && *angle == 80.0f, "T21.2: saving reaches the instances, also those of a child class");
        openClass(childId);
        if (m_stage)
        {
            m_scene.name(m_scene.childrenOf(m_stage->draft.root(m_scene))[0]) = "Changed";
            beginEdit("Edit");
            commit();
        }
        closeClass(false);
        check(!m_stage && m_scene.name(m_scene.childrenOf(gate)[0]) == "Panel", "T21.2: discarding leaves everything as it was");
        m_scene.destroyEntity(door);
        m_scene.destroyEntity(gate);
        commit();
        m_assets->removeClass(childId);
        m_assets->removeClass(baseId);
        removeFiles();
        check(m_scene.entityCount() == before, "T21.2: nothing is left behind");
    }

    // Opening and closing swap the scene, so they happen between frames of the interface.
    void EditorApp::updateClassStage()
    {
        adoptStageEntities();
        if (m_closeClassNext) closeClass(m_closeClassNext == 1);
        m_closeClassNext = 0;
        if (const u64 id = std::exchange(m_openClassNext, 0)) openClass(id);
    }
}
