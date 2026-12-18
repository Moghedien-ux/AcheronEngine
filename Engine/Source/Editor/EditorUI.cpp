#include <Acheron/Editor/EditorUI.h>
#include <Acheron/Application/Engine.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Core/Profiler.h>
#include <Acheron/RHI/D3D12SwapChain.h>
#include <Acheron/Scene/RealmTemplate.h>
#include <commdlg.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>

namespace acheron
{
    namespace
    {
        std::string openFileDialog(HWND owner, const char* filter, const char* title)
        {
            char buf[MAX_PATH]{};
            OPENFILENAMEA ofn{};
            ofn.lStructSize = sizeof(ofn);
            ofn.hwndOwner   = owner;
            ofn.lpstrFilter = filter;
            ofn.lpstrFile   = buf;
            ofn.nMaxFile    = sizeof(buf);
            ofn.lpstrTitle  = title;
            ofn.Flags       = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
            return GetOpenFileNameA(&ofn) ? std::string(buf) : std::string{};
        }

        std::string saveFileDialog(HWND owner, const char* filter, const char* defaultExt, const char* title, const char* defName = "realm.achscene")
        {
            char buf[MAX_PATH]{};
            std::snprintf(buf, sizeof(buf), "%s", defName);
            OPENFILENAMEA ofn{};
            ofn.lStructSize = sizeof(ofn);
            ofn.hwndOwner   = owner;
            ofn.lpstrFilter = filter;
            ofn.lpstrFile   = buf;
            ofn.nMaxFile    = sizeof(buf);
            ofn.lpstrDefExt = defaultExt;
            ofn.lpstrTitle  = title;
            ofn.Flags       = OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR;
            return GetSaveFileNameA(&ofn) ? std::string(buf) : std::string{};
        }

        std::string toLowerCopy(std::string s)
        {
            for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return s;
        }

        bool isDescendantOf(const Scene& scene, ecs::EntityId candidate, ecs::EntityId ancestor)
        {
            ecs::EntityId cur = candidate;
            int guard = 0;
            while (cur.isValid() && scene.registry().isAlive(cur) && guard++ < 64)
            {
                if (cur == ancestor) return true;
                const auto* tr = scene.registry().tryGet<ecs::TransformComponent>(cur);
                cur = tr ? tr->parent : ecs::kNullEntity;
            }
            return false;
        }

        bool subtreeMatchesFilter(const Scene& scene, ecs::EntityId e, const std::string& filterLower)
        {
            if (filterLower.empty()) return true;
            const auto* tag = scene.registry().tryGet<ecs::TagComponent>(e);
            if (tag && toLowerCopy(tag->name).find(filterLower) != std::string::npos) return true;
            if (const auto* tr = scene.registry().tryGet<ecs::TransformComponent>(e))
            {
                for (const auto ch : tr->children)
                {
                    if (scene.registry().isAlive(ch) && subtreeMatchesFilter(scene, ch, filterLower))
                        return true;
                }
            }
            return false;
        }
    }

    EditorUI::EditorUI(rhi::D3D12Device& device, HWND hwnd, DXGI_FORMAT backBufferFormat)
        : m_device(device)
    {
        m_ui = std::make_unique<ui::AcheronUI>(device, hwnd, backBufferFormat);
        m_forgeProps.push_back({ "pulseSpeed", "Pulse Speed", PropertyType::Float, "2.5f" });
        m_forgeProps.push_back({ "energyColor", "Energy Color", PropertyType::Color3, "{ 0.2f, 0.85f, 1.0f }" });
        m_forgeProps.push_back({ "activeOnSpawn", "Active On Spawn", PropertyType::Bool, "true" });
    }

    EditorUI::~EditorUI() = default;

    bool EditorUI::handleWin32Message(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
    {
        return m_ui && m_ui->handleWin32Message(hwnd, msg, wp, lp);
    }

    bool EditorUI::wantsCaptureMouse() const noexcept
    {
        return m_ui && m_ui->wantsCaptureMouse();
    }

    bool EditorUI::wantsCaptureKeyboard() const noexcept
    {
        return m_ui && m_ui->wantsCaptureKeyboard();
    }

    void EditorUI::beginFrame(u32 screenW, u32 screenH, f32 dt, f32 elapsedTime)
    {
        m_ui->beginFrame(screenW, screenH, dt, elapsedTime);
    }

    void EditorUI::endFrame()
    {
        m_ui->endFrame();
    }

    void EditorUI::render(ID3D12GraphicsCommandList* cmdList, u32 frameSlot)
    {
        m_ui->render(cmdList, frameSlot);
    }

    void EditorUI::openScriptInStudio(Engine& engine, const std::string& scriptPath)
    {
        const auto resolved = engine.projectManager().resolvePath(scriptPath);
        auto txt = engine.projectManager().readTextFile(resolved);
        if (!txt)
        {
            m_scriptStatusOk  = false;
            m_scriptStatusMsg = txt.error();
            return;
        }
        m_openScriptPath  = engine.projectManager().makeProjectRelative(resolved);
        m_scriptText      = *txt;
        m_scriptDirty     = false;
        m_scriptStatusOk  = true;
        m_scriptStatusMsg = "Loaded '" + m_openScriptPath + "' — press Ctrl+S to save & hot-reload.";
        m_activeBottomTab = 1; // Script Studio tab
        showBottomDock    = true;
    }

    void EditorUI::buildLayout(Engine& engine)
    {
        using namespace ui;
        auto& ui = *m_ui;

        const f32 sw = ui.screenWidth();
        const f32 sh = ui.screenHeight();

        // Update live FPS / GPU sparkline history
        m_fpsHistory[m_historyHead] = engine.timer().fps();
        m_gpuHistory[m_historyHead] = Profiler::instance().lastTotalGpuMs();
        m_historyHead = (m_historyHead + 1) % m_fpsHistory.size();

        if (m_requestedBottomTab >= 0)
        {
            m_activeBottomTab    = std::clamp(m_requestedBottomTab, 0, 11);
            showBottomDock       = true;
            m_requestedBottomTab = -1;
        }

        // Clean Fullscreen / Standalone Runtime Mode
        if (minimalUiMode || engine.isStandaloneMode())
        {
            m_viewportRect = { 0.0f, 0.0f, sw, sh };
            if (engine.mode() != EngineMode::Edit)
            {
                drawPlayModeHud(engine, { 0.0f, 0.0f, sw, sh });
            }
            else if (!engine.isStandaloneMode())
            {
                ui.setLayer(DrawLayer::Overlay);
                const Rect pill{ sw - 210.0f, 12.0f, 198.0f, 28.0f };
                ui.registerPanelRect(pill);
                ui.drawRect(pill, Theme::bgPanel.withAlpha(0.88f), 6.0f, Theme::borderStrong, 1.0f, 6.0f);
                if (ui.button("exit_clean_mode", pill, "Exit Clean Mode (F11)", ButtonStyle::ghost()))
                    minimalUiMode = false;
                ui.setLayer(DrawLayer::Base);
            }
            return;
        }

        constexpr f32 kMenuH    = 28.0f;
        constexpr f32 kToolbarH = 40.0f;
        const f32 topY = kMenuH + kToolbarH;

        const f32 bottomH = showBottomDock ? std::clamp(m_bottomDockH, 165.0f, sh * 0.56f) : 0.0f;
        const f32 midH    = (std::max)(140.0f, sh - topY - bottomH);
        const f32 leftW   = showHierarchy ? std::clamp(m_leftPanelW, 195.0f, sw * 0.34f) : 0.0f;
        const f32 rightW  = showInspector ? std::clamp(m_rightPanelW, 270.0f, sw * 0.38f) : 0.0f;

        const Rect menuRect{ 0.0f, 0.0f, sw, kMenuH };
        const Rect toolbarRect{ 0.0f, kMenuH, sw, kToolbarH };
        const Rect leftRect{ 0.0f, topY, leftW, midH };
        const Rect rightRect{ sw - rightW, topY, rightW, midH };
        const Rect bottomRect{ 0.0f, topY + midH, sw, bottomH };
        const Rect vpRect{
            leftW + (showHierarchy ? 2.0f : 0.0f),
            topY + 1.0f,
            (std::max)(120.0f, sw - leftW - rightW - (showHierarchy ? 2.0f : 0.0f) - (showInspector ? 2.0f : 0.0f)),
            (std::max)(120.0f, midH - 2.0f)
        };
        m_viewportRect = { vpRect.x, vpRect.y, vpRect.w, vpRect.h };

        // Register panel hit rects so 3D viewport camera/gizmo input never leaks through UI chrome
        ui.registerPanelRect(menuRect);
        ui.registerPanelRect(toolbarRect);
        if (showHierarchy)  ui.registerPanelRect(leftRect);
        if (showInspector)  ui.registerPanelRect(rightRect);
        if (showBottomDock) ui.registerPanelRect(bottomRect);

        // Draw Studio Panels
        drawMenuBar(engine, menuRect);
        drawToolbar(engine, toolbarRect);
        if (showHierarchy)  drawHierarchyPanel(engine, leftRect);
        if (showInspector)  drawInspectorPanel(engine, rightRect);
        if (showBottomDock) drawBottomDock(engine, bottomRect);

        // Resizable Studio Splitters
        if (showHierarchy)
            ui.splitterVertical("split_left", leftW - 2.0f, topY, midH, m_leftPanelW, 195.0f, sw * 0.34f, false);
        if (showInspector)
            ui.splitterVertical("split_right", sw - rightW - 2.0f, topY, midH, m_rightPanelW, 270.0f, sw * 0.38f, true);
        if (showBottomDock)
            ui.splitterHorizontal("split_bottom", 0.0f, topY + midH - 2.0f, sw, m_bottomDockH, 165.0f, sh * 0.56f, true);

        // Center 3D Viewport Frame & Floating HUD / 3D Orientation ViewCube
        drawViewportOverlays(engine, vpRect);

        // Script Editor Floating Windows (overlay layer, detachable from bottom dock)
        ui.setLayer(ui::DrawLayer::Overlay);
        drawScriptEditorWindow(engine);
        drawAssetEditorWindow(engine);
        ui.setLayer(ui::DrawLayer::Base);

        if (engine.mode() != EngineMode::Edit)
        {
            drawPlayModeHud(engine, vpRect);
        }

        // Modals (Controls / Package Standalone Game)
        drawModals(engine);
    }

    // =========================================================================
    // Top Studio Menu Bar with Shadowed Cascading Dropdowns
    // =========================================================================
    void EditorUI::drawMenuBar(Engine& engine, ui::Rect r)
    {
        using namespace ui;
        auto& ui = *m_ui;

        ui.drawRect(r, Theme::bgMenuBar, 0.0f);
        ui.drawLine({ r.x, r.bottom() - 1.0f }, { r.right(), r.bottom() - 1.0f }, 1.0f, Theme::borderSubtle);

        // Brand emblem
        ui.drawCircle({ r.x + 15.0f, r.y + r.h * 0.5f }, 5.0f, Theme::accentAmber, Theme::accentCyan.withAlpha(0.7f), 1.0f, 3.0f);
        ui.drawText({ r.x + 26.0f, r.y + 6.0f }, "ACHERON", FontId::Bold, Theme::textPrimary);
        ui.drawText({ r.x + 100.0f, r.y + 7.0f }, "15.0", FontId::Small, Theme::accentCyan);

        static constexpr const char* kMenus[] = { "File", "Edit", "Create", "Tools", "View", "Build", "Help" };
        f32 mx = r.x + 134.0f;
        std::array<Rect, 7> menuRects{};

        for (int i = 0; i < 7; ++i)
        {
            const f32 mw = ui.fonts().measureText(FontId::Regular, kMenus[i]).x + 18.0f;
            menuRects[static_cast<usize>(i)] = { mx, r.y + 2.0f, mw, r.h - 4.0f };
            const bool isOpen = (m_openMenuIdx == i);
            const bool hov    = ui.isHovered(menuRects[static_cast<usize>(i)]);
            if (isOpen || hov)
            {
                ui.drawRect(menuRects[static_cast<usize>(i)],
                    isOpen ? Theme::bgElevated : Theme::bgSurfaceHover, 4.0f,
                    isOpen ? Theme::borderStrong : Theme::transparent, isOpen ? 1.0f : 0.0f);
            }
            ui.drawTextAligned(menuRects[static_cast<usize>(i)], kMenus[i], FontId::Regular,
                isOpen ? Theme::accentCyan : Theme::textPrimary, TextAlign::Center, 0.0f);

            if (hov && ui.mousePressed(0))
            {
                m_openMenuIdx = isOpen ? -1 : i;
            }
            else if (hov && m_openMenuIdx >= 0 && m_openMenuIdx != i)
            {
                m_openMenuIdx = i;
            }
            mx += mw + 2.0f;
        }

        // Right-aligned Hardware Telemetry Pill (DX12 Deferred | DXR 1.1 | FPS | GPU)
        const bool dxrActive = engine.renderer().isDxrSupported() && engine.renderer().settings().raytracingEnabled;
        char statusBuf[192];
        std::snprintf(statusBuf, sizeof(statusBuf), "DX12 DEFERRED  |  DXR 1.1 %s  |  %.0f FPS (%.2f ms GPU)",
            dxrActive ? "ON" : "OFF",
            engine.timer().fps(),
            Profiler::instance().lastTotalGpuMs());
        const f32 statW = ui.fonts().measureText(FontId::Small, statusBuf).x + 28.0f;
        const Rect statRect{ r.right() - statW - 8.0f, r.y + 4.0f, statW, r.h - 8.0f };
        ui.drawRect(statRect, Theme::bgSurface, 4.0f, Theme::borderSubtle, 1.0f);
        ui.drawCircle({ statRect.x + 10.0f, statRect.y + statRect.h * 0.5f }, 3.5f,
            dxrActive ? Theme::accentEmerald : Theme::accentAmber, Theme::transparent, 0.0f, 2.0f);
        ui.drawTextAligned({ statRect.x + 16.0f, statRect.y, statRect.w - 20.0f, statRect.h },
            statusBuf, FontId::Small, Theme::textSecondary, TextAlign::Left, 2.0f);

        // Deferred shadowed dropdown menu
        if (m_openMenuIdx >= 0 && m_openMenuIdx < 7)
        {
            const int openIdx = m_openMenuIdx;
            const Rect anchor = menuRects[static_cast<usize>(openIdx)];
            ui.deferPopupDraw([this, &engine, openIdx, anchor]() {
                auto& u = *m_ui;
                struct MenuItem
                {
                    const char* label;
                    const char* shortcut;
                    std::function<void()> action;
                    bool separator{ false };
                    bool checked{ false };
                    bool showCheck{ false };
                };
                std::vector<MenuItem> items;
                auto add = [&](const char* lbl, const char* sc, std::function<void()> fn) {
                    items.push_back({ lbl, sc, std::move(fn), false, false, false });
                };
                auto addToggle = [&](const char* lbl, const char* sc, bool val, std::function<void()> fn) {
                    items.push_back({ lbl, sc, std::move(fn), false, val, true });
                };
                auto sep = [&]() { items.push_back({ "", "", {}, true, false, false }); };

                if (openIdx == 0) // File
                {
                    add("New Empty Realm", "Ctrl+N", [&]() { engine.createNewEmptyScene(); });
                    add("Starter: Citadel Highland", "", [&]() { engine.loadPreset(ScenePreset::PbrShowcase); });
                    add("Starter: Alpine Canyon", "", [&]() { engine.loadPreset(ScenePreset::OutdoorTerrain); });
                    add("Starter: Material & Lighting Lab", "", [&]() { engine.loadPreset(ScenePreset::SolarOrrery); });
                    add("Starter: Physics Sandbox", "", [&]() { engine.loadPreset(ScenePreset::PhysicsDemolition); });
                    sep();
                    for (const auto& tpl : RealmTemplateRegistry::instance().listAll())
                    {
                        const u32 pid = tpl.presetId;
                        add(tpl.displayName.c_str(), "", [&engine, pid]() { engine.loadPreset(static_cast<ScenePreset>(pid)); });
                    }
                    add("Sample: Siberian Abyss Cavern", "", [&]() { engine.loadPreset(ScenePreset::SiberianAbyss); });
                    add("Sample: Glacial Tomb Expedition", "", [&]() { engine.loadPreset(ScenePreset::GlacialTomb); });
                    add("Sample: Eclipse Ritual Survival", "", [&]() { engine.loadPreset(ScenePreset::EclipseRitual); });
                    add("Sample: Aether Storm Arena", "", [&]() { engine.loadPreset(ScenePreset::StormRoyale); });
                    sep();
                    add("Open Realm (.achscene)...", "", [&]() {
                        const auto p = openFileDialog(engine.window().handle(), "Acheron Realm (*.achscene)\0*.achscene\0All Files\0*.*\0", "Open Realm");
                        if (!p.empty()) engine.loadSceneFromPath(p);
                    });
                    add("Save Realm As...", "", [&]() {
                        const auto p = saveFileDialog(engine.window().handle(), "Acheron Realm (*.achscene)\0*.achscene\0", "achscene", "Save Realm");
                        if (!p.empty()) engine.saveSceneToPath(p);
                    });
                    sep();
                    add("Import 3D Mesh (.glb / .gltf)...", "", [&]() {
                        const auto p = openFileDialog(engine.window().handle(), "glTF Models (*.glb;*.gltf)\0*.glb;*.gltf\0", "Import glTF");
                        if (!p.empty()) engine.importGltfFromPath(p);
                    });
                    add("Import 3D Mesh (.obj)...", "", [&]() {
                        const auto p = openFileDialog(engine.window().handle(), "OBJ Models (*.obj)\0*.obj\0", "Import OBJ");
                        if (!p.empty()) engine.importObjFromPath(p);
                    });
                    add("Import Texture (.png / .jpg)...", "", [&]() {
                        const auto p = openFileDialog(engine.window().handle(), "Images (*.png;*.jpg;*.bmp)\0*.png;*.jpg;*.bmp\0", "Import Texture");
                        if (!p.empty()) engine.importTextureFromPath(p);
                    });
                    sep();
                    add("Exit Acheron Studio", "Alt+F4", [&]() { engine.requestQuit(); });
                }
                else if (openIdx == 1) // Edit
                {
                    add("Undo", "Ctrl+Z", [&]() { engine.undo(); });
                    add("Redo", "Ctrl+Y", [&]() { engine.redo(); });
                    sep();
                    add("Duplicate Selected", "Ctrl+D", [&]() {
                        if (engine.selectedEntity().isValid())
                        {
                            engine.pushUndoSnapshot();
                            engine.setSelectedEntity(engine.scene().duplicateEntity(engine.selectedEntity()));
                        }
                    });
                    add("Snap Selected to Ground", "End", [&]() {
                        if (engine.selectedEntity().isValid()) engine.snapEntityToGround(engine.selectedEntity());
                    });
                    add("Delete Selected", "Del", [&]() {
                        if (engine.selectedEntity().isValid())
                        {
                            engine.pushUndoSnapshot();
                            engine.scene().destroyEntity(engine.selectedEntity());
                            engine.setSelectedEntity(ecs::kNullEntity);
                        }
                    });
                    sep();
                    add("Reload All HLSL Shaders", "F5", [&]() { engine.renderer().reloadShaders(); });
                }
                else if (openIdx == 2) // Create
                {
                    const Vec3 sp = engine.camera().position() + engine.camera().forward() * 6.5f;
                    add("Playable Sentinel Hero", "", [&, sp]() {
                        engine.pushUndoSnapshot();
                        const auto e = engine.scene().spawnCharacter(engine.assets(), "Sentinel_Hero", sp, "SentinelAvatar", "Idle");
                        engine.scene().updateAnimations(0.0f, engine.assets(), false);
                        engine.scene().updateWorldTransforms();
                        engine.setSelectedEntity(e);
                    });
                    add("Aether Golem Guardian", "", [&, sp]() {
                        engine.pushUndoSnapshot();
                        const auto e = engine.scene().spawnGolem(engine.assets(), "Aether_Golem", sp, {});
                        engine.scene().updateAnimations(0.0f, engine.assets(), false);
                        engine.scene().updateWorldTransforms();
                        engine.setSelectedEntity(e);
                    });
                    sep();
                    add("Cube (Physics)", "", [&, sp]() {
                        engine.pushUndoSnapshot();
                        engine.setSelectedEntity(engine.scene().spawnPrimitive(engine.assets(), "Cube", "Cube", "StoneAshlar", sp));
                    });
                    add("Sphere (PBR)", "", [&, sp]() {
                        engine.pushUndoSnapshot();
                        engine.setSelectedEntity(engine.scene().spawnPrimitive(engine.assets(), "Sphere", "Sphere", "BrushedSteel", sp, Vec3::one(), ecs::BodyType::Dynamic, 2.0f, ecs::ColliderShape::Sphere));
                    });
                    add("Blossom Tree", "", [&, sp]() {
                        engine.pushUndoSnapshot();
                        const Vec3 gp{ sp.x, engine.scene().sampleGroundHeight(sp.x, sp.z), sp.z };
                        engine.setSelectedEntity(engine.scene().spawnWorldProp(engine.assets(), "Blossom_Tree", "BlossomTree", gp));
                    });
                    add("Shrine Lantern", "", [&, sp]() {
                        engine.pushUndoSnapshot();
                        const Vec3 gp{ sp.x, engine.scene().sampleGroundHeight(sp.x, sp.z), sp.z };
                        engine.setSelectedEntity(engine.scene().spawnWorldProp(engine.assets(), "Stone_Lantern", "StoneLantern", gp));
                    });
                    add("Point Light", "", [&, sp]() {
                        engine.pushUndoSnapshot();
                        const auto e = engine.scene().createEntity("PointLight");
                        engine.scene().registry().get<ecs::TransformComponent>(e).position = sp;
                        auto& l = engine.scene().registry().emplace<ecs::LightComponent>(e);
                        l.type = ecs::LightType::Point; l.color = { 1.0f, 0.85f, 0.55f }; l.intensity = 18.0f; l.range = 16.0f;
                        engine.scene().updateWorldTransforms();
                        engine.setSelectedEntity(e);
                    });
                    add("Projected PBR Decal", "", [&, sp]() {
                        engine.pushUndoSnapshot();
                        const auto e = engine.scene().createEntity("Decal_Runes");
                        auto& tr = engine.scene().registry().get<ecs::TransformComponent>(e);
                        tr.position = { sp.x, engine.scene().sampleGroundHeight(sp.x, sp.z) + 0.1f, sp.z };
                        tr.scale = { 4.2f, 2.0f, 4.2f };
                        engine.scene().registry().emplace<ecs::DecalComponent>(e);
                        engine.scene().updateWorldTransforms();
                        engine.setSelectedEntity(e);
                    });
                    add("Trigger Volume", "", [&, sp]() {
                        engine.pushUndoSnapshot();
                        const auto e = engine.scene().createEntity("Trigger_Zone");
                        engine.scene().registry().get<ecs::TransformComponent>(e).position = sp;
                        engine.scene().registry().emplace<ecs::TriggerVolumeComponent>(e);
                        engine.scene().updateWorldTransforms();
                        engine.setSelectedEntity(e);
                    });
                    add("Destructible Crate", "", [&, sp]() {
                        engine.pushUndoSnapshot();
                        const Vec3 gp{ sp.x, engine.scene().sampleGroundHeight(sp.x, sp.z) + 0.55f, sp.z };
                        const auto e = engine.scene().spawnPrimitive(engine.assets(), "Destructible_Crate", "Cube", "CarvedLimestone", gp, { 1.2f, 1.1f, 1.2f }, ecs::BodyType::Static, 80.0f);
                        engine.scene().registry().emplace<ecs::DestructibleComponent>(e);
                        engine.scene().updateWorldTransforms();
                        engine.setSelectedEntity(e);
                    });
                    add("Ritual Generator (QTE)", "", [&, sp]() {
                        engine.pushUndoSnapshot();
                        const Vec3 gp{ sp.x, engine.scene().sampleGroundHeight(sp.x, sp.z), sp.z };
                        const auto e = engine.scene().spawnWorldProp(engine.assets(), "Ritual_Generator", "RunicObelisk", gp);
                        engine.scene().registry().emplace<ecs::ObjectiveComponent>(e);
                        engine.scene().updateWorldTransforms();
                        engine.setSelectedEntity(e);
                    });
                    add("Grapple Anchor", "", [&, sp]() {
                        engine.pushUndoSnapshot();
                        const auto e = engine.scene().spawnPrimitive(engine.assets(), "Grapple_Anchor", "Torus", "BrushedGold", sp + Vec3{ 0, 2.5f, 0 }, { 0.65f, 0.65f, 0.65f }, ecs::BodyType::Static, 20.0f);
                        engine.scene().registry().emplace<ecs::GrappleAnchorComponent>(e);
                        engine.scene().updateWorldTransforms();
                        engine.setSelectedEntity(e);
                    });
                    add("Refractive Glacial Ice", "", [&, sp]() {
                        engine.pushUndoSnapshot();
                        const Vec3 gp{ sp.x, engine.scene().sampleGroundHeight(sp.x, sp.z), sp.z };
                        const auto e = engine.scene().spawnPrimitive(engine.assets(), "Glacial_Ice_Cluster", "AetherCrystalCluster", "GlacialIceCrystal", gp, { 1.25f, 1.45f, 1.25f }, ecs::BodyType::Static, 100.0f);
                        if (auto* mr = engine.scene().registry().tryGet<ecs::MeshRendererComponent>(e)) mr->useMeshSubmeshMaterials = false;
                        engine.scene().updateWorldTransforms();
                        engine.setSelectedEntity(e);
                    });
                    add("Climbable Crag Wall", "", [&, sp]() {
                        engine.pushUndoSnapshot();
                        const Vec3 gp{ sp.x, engine.scene().sampleGroundHeight(sp.x, sp.z) + 2.6f, sp.z };
                        const auto e = engine.scene().spawnPrimitive(engine.assets(), "IceAxe_Crag_Wall", "Cube", "CavernDarkStone", gp, { 3.2f, 5.2f, 0.8f }, ecs::BodyType::Static, 500.0f);
                        engine.scene().registry().emplace<ecs::ClimbableSurfaceComponent>(e);
                        engine.scene().updateWorldTransforms();
                        engine.setSelectedEntity(e);
                    });
                    add("Rope-Arrow Winch", "", [&, sp]() {
                        engine.pushUndoSnapshot();
                        const Vec3 gp{ sp.x, engine.scene().sampleGroundHeight(sp.x, sp.z) + 1.2f, sp.z };
                        const auto e = engine.scene().spawnPrimitive(engine.assets(), "RopeArrow_Winch", "Cylinder", "BrushedGold", gp, { 0.65f, 1.4f, 0.65f }, ecs::BodyType::Static, 60.0f);
                        engine.scene().registry().emplace<ecs::RopeTetherComponent>(e);
                        engine.scene().updateWorldTransforms();
                        engine.setSelectedEntity(e);
                    });
                    add("Ember Fire Emitter", "", [&, sp]() {
                        engine.pushUndoSnapshot();
                        const auto e = engine.scene().createEntity("EmberFire");
                        engine.scene().registry().get<ecs::TransformComponent>(e).position = sp;
                        auto& em = engine.scene().registry().emplace<ecs::EmberEmitterComponent>(e);
                        em.settings = EmberEmitterSettings::fromPreset(EmberPreset::Campfire);
                        engine.scene().updateWorldTransforms();
                        engine.setSelectedEntity(e);
                    });
                    add("Cinematic Camera Track", "", [&, sp]() {
                        engine.pushUndoSnapshot();
                        const auto e = engine.scene().createEntity("CineCamera_Rig");
                        auto& tr = engine.scene().registry().get<ecs::TransformComponent>(e);
                        tr.position = sp;
                        auto& mt = engine.scene().registry().emplace<ecs::MotionTrackComponent>(e);
                        mt.animateCamera = true;
                        mt.duration = 6.0f;
                        MotionKeyframe k0{}; k0.time = 0.0f; k0.position = sp; k0.rotationDeg = { 12.0f, 0.0f, 0.0f }; k0.cameraFov = 58.0f;
                        MotionKeyframe k1{}; k1.time = 3.0f; k1.position = sp + Vec3{ 6.0f, 2.5f, 4.0f }; k1.rotationDeg = { 16.0f, -35.0f, 0.0f }; k1.cameraFov = 48.0f;
                        MotionKeyframe k2{}; k2.time = 6.0f; k2.position = sp; k2.rotationDeg = { 12.0f, 0.0f, 0.0f }; k2.cameraFov = 58.0f;
                        mt.keyframes = { k0, k1, k2 };
                        engine.scene().updateWorldTransforms();
                        engine.setSelectedEntity(e);
                        m_activeBottomTab = 5;
                        showBottomDock = true;
                    });
                }
                else if (openIdx == 3) // Tools
                {
                    add("Select & Gizmo Tool", "Q", [&]() { engine.setToolMode(EditorToolMode::Select); });
                    add("Landscape Sculptor & Erosion", "", [&]() { engine.setToolMode(EditorToolMode::LandscapeSculpt); m_activeBottomTab = 4; showBottomDock = true; });
                    add("Foliage Brush & Eraser", "", [&]() { engine.setToolMode(EditorToolMode::FoliagePaint); m_activeBottomTab = 4; showBottomDock = true; });
                    sep();
                    add("Script Studio IDE (.achs)", "", [&]() { m_activeBottomTab = 1; showBottomDock = true; });
                    add("Conduit Visual Scripting", "", [&]() { m_activeBottomTab = 2; showBottomDock = true; });
                    add("Prism Node Shader Graph", "", [&]() { m_activeBottomTab = 3; showBottomDock = true; });
                    add("Multi-Track Sequencer", "", [&]() { m_activeBottomTab = 5; showBottomDock = true; });
                    add("Surface & PBR Material Studio", "", [&]() { m_activeBottomTab = 6; showBottomDock = true; });
                    add("Animation & Rig Studio", "", [&]() { m_activeBottomTab = 7; showBottomDock = true; });
                    add("Re-Bake A* NavMesh Grid", "", [&]() { engine.scene().navGrid().bake(engine.scene()); });
                }
                else if (openIdx == 4) // View
                {
                    addToggle("Realm Outliner", "", showHierarchy, [&]() { showHierarchy = !showHierarchy; });
                    addToggle("Entity Inspector", "", showInspector, [&]() { showInspector = !showInspector; });
                    addToggle("Studio Workbench Dock", "", showBottomDock, [&]() { showBottomDock = !showBottomDock; });
                    addToggle("Viewport HUD & ViewCube", "", showViewportHud, [&]() { showViewportHud = !showViewportHud; });
                    sep();
                    addToggle("Hardware DXR 1.1 Raytracing", "", engine.renderer().settings().raytracingEnabled,
                        [&]() { engine.renderer().settings().raytracingEnabled = !engine.renderer().settings().raytracingEnabled; });
                    addToggle("Wireframe Overlay", "Z", engine.renderer().settings().wireframeMode,
                        [&]() { engine.renderer().settings().wireframeMode = !engine.renderer().settings().wireframeMode; });
                    add("Clean Viewport Mode", "F11", [&]() { minimalUiMode = !minimalUiMode; });
                    add("Reset Studio Camera", "", [&]() { engine.camera().reset(); });
                }
                else if (openIdx == 5) // Build
                {
                    add("Build C++23 Project Live", "", [&]() { engine.triggerCppRebuildAsync(); m_activeBottomTab = 8; showBottomDock = true; });
                    add("Open C++ Class Forge", "", [&]() { m_activeBottomTab = 8; showBottomDock = true; });
                    sep();
                    add("Package Standalone Game...", "", [&]() {
                        const auto outDir = engine.projectManager().info().rootDir / "Builds" / "StandaloneWindows64";
                        auto res = engine.projectManager().packageStandaloneGame(outDir, engine.scene(), engine.assets());
                        m_lastPackageOutDir = outDir;
                        m_packageResultMsg  = res ? *res : ("Package failed: " + res.error());
                        m_showPackagePopup  = true;
                    });
                    add("Capture High-Res Screenshot", "F12", [&]() { engine.requestScreenshot("acheron_screenshot.bmp"); });
                }
                else if (openIdx == 6) // Help
                {
                    add("Controls & Shortcuts Guide", "", [&]() { showControlsPopup = true; });
                    add("GPU Telemetry & Pass Timings", "", [&]() { m_activeBottomTab = 10; showBottomDock = true; });
                    add("Studio Console", "", [&]() { m_activeBottomTab = 11; showBottomDock = true; });
                }

                f32 menuH = 12.0f;
                for (const auto& it : items) menuH += it.separator ? 9.0f : 26.0f;
                const f32 menuW = 248.0f;
                const Rect dropRect{ std::clamp(anchor.x, 4.0f, u.screenWidth() - menuW - 4.0f), anchor.bottom() + 2.0f, menuW, menuH };
                u.registerPanelRect(dropRect);
                u.drawRect(dropRect, Theme::bgElevated, 6.0f, Theme::borderStrong, 1.0f, 12.0f);

                f32 iy = dropRect.y + 6.0f;
                bool clickedItem = false;
                for (const auto& it : items)
                {
                    if (it.separator)
                    {
                        u.drawLine({ dropRect.x + 8.0f, iy + 4.0f }, { dropRect.right() - 8.0f, iy + 4.0f }, 1.0f, Theme::borderSubtle);
                        iy += 9.0f;
                        continue;
                    }
                    const Rect row{ dropRect.x + 4.0f, iy, dropRect.w - 8.0f, 24.0f };
                    const bool hov = row.contains(u.mousePos());
                    if (hov) u.drawRect(row, Theme::accentCyanDk.withAlpha(0.45f), 4.0f);
                    if (it.showCheck && it.checked)
                        u.drawCheckmark({ row.x + 11.0f, row.y + 12.0f }, 8.0f, Theme::accentCyan);
                    u.drawTextAligned({ row.x + (it.showCheck ? 22.0f : 8.0f), row.y, row.w - 70.0f, row.h },
                        it.label, FontId::Regular, hov ? Color::hex(0xFFFFFF) : Theme::textPrimary, TextAlign::Left, 0.0f);
                    if (it.shortcut && it.shortcut[0])
                        u.drawTextAligned({ row.x, row.y, row.w - 8.0f, row.h },
                            it.shortcut, FontId::Small, Theme::textMuted, TextAlign::Right, 0.0f);
                    if (hov && u.mousePressed(0))
                    {
                        if (it.action) it.action();
                        m_openMenuIdx = -1;
                        clickedItem   = true;
                    }
                    iy += 26.0f;
                }
                if (!clickedItem && u.mousePressed(0) && !dropRect.contains(u.mousePos()) && !anchor.contains(u.mousePos()))
                {
                    m_openMenuIdx = -1;
                }
            });
        }
    }

    // =========================================================================
    // Main Studio Toolbar (Tools, Gizmos, Play Transport, Quick Jumps)
    // =========================================================================
    void EditorUI::drawToolbar(Engine& engine, ui::Rect r)
    {
        using namespace ui;
        auto& ui = *m_ui;

        ui.drawRectGrad(r, Theme::bgToolbarTop, Theme::bgToolbarBot, 0.0f);
        ui.drawLine({ r.x, r.bottom() - 1.0f }, { r.right(), r.bottom() - 1.0f }, 1.0f, Theme::borderSubtle);

        f32 x = r.x + 10.0f;
        const f32 y = r.y + 6.0f;
        const f32 h = 28.0f;

        // Left: Studio Tool Mode Pills
        if (ui.toggleButton("tool_sel", { x, y, 60.0f, h }, "Select", engine.toolMode() == EditorToolMode::Select, Theme::accentCyan))
            engine.setToolMode(EditorToolMode::Select);
        x += 63.0f;
        if (ui.toggleButton("tool_lnd", { x, y, 78.0f, h }, "Landscape", engine.toolMode() == EditorToolMode::LandscapeSculpt, Theme::accentAmber))
        { engine.setToolMode(EditorToolMode::LandscapeSculpt); m_activeBottomTab = 4; showBottomDock = true; }
        x += 81.0f;
        if (ui.toggleButton("tool_fol", { x, y, 64.0f, h }, "Foliage", engine.toolMode() == EditorToolMode::FoliagePaint, Theme::accentEmerald))
        { engine.setToolMode(EditorToolMode::FoliagePaint); m_activeBottomTab = 4; showBottomDock = true; }
        x += 72.0f;

        // Separator
        ui.drawLine({ x, y + 3.0f }, { x, y + h - 3.0f }, 1.0f, Theme::borderStrong);
        x += 8.0f;

        // Gizmo Transform Modes
        auto& gz = engine.gizmo();
        if (ui.toggleButton("gz_tr", { x, y, 52.0f, h }, "Move", gz.mode == GizmoMode::Translate, Theme::accentAmber))
            gz.mode = GizmoMode::Translate;
        x += 55.0f;
        if (ui.toggleButton("gz_rt", { x, y, 52.0f, h }, "Rotate", gz.mode == GizmoMode::Rotate, Theme::accentAmber))
            gz.mode = GizmoMode::Rotate;
        x += 55.0f;
        if (ui.toggleButton("gz_sc", { x, y, 50.0f, h }, "Scale", gz.mode == GizmoMode::Scale, Theme::accentAmber))
            gz.mode = GizmoMode::Scale;
        x += 54.0f;
        if (ui.toggleButton("gz_sp", { x, y, 52.0f, h }, gz.space == GizmoSpace::World ? "World" : "Local", gz.space == GizmoSpace::Local, Theme::accentSky))
            gz.space = (gz.space == GizmoSpace::World) ? GizmoSpace::Local : GizmoSpace::World;
        x += 56.0f;
        if (ui.toggleButton("gz_sn", { x, y, 48.0f, h }, "Snap", gz.snapToGrid, Theme::accentViolet))
            gz.snapToGrid = !gz.snapToGrid;

        // Center: Prominent Play / Pause / Step / Stop Transport Capsule
        const bool isEdit   = (engine.mode() == EngineMode::Edit);
        const bool isPlay   = (engine.mode() == EngineMode::Play);
        const bool isPaused = (engine.mode() == EngineMode::Paused);
        const f32 capW = 228.0f;
        const f32 capX = (std::max)(x + 12.0f, r.x + (r.w - capW) * 0.5f);
        const Rect capRect{ capX, y - 1.0f, capW, h + 2.0f };
        ui.drawRect(capRect, Theme::bgPanelDeep, 7.0f,
            isPlay ? Theme::accentEmerald : (isPaused ? Theme::accentAmber : Theme::borderStrong), 1.0f);

        // Play button
        const Rect playR{ capX + 4.0f, y + 2.0f, 74.0f, h - 4.0f };
        if (ui.button("tb_play", playR, "   Play", isPlay ? ButtonStyle::accent(Theme::accentEmerald) : ButtonStyle{}))
        {
            if (isEdit) engine.enterPlayMode();
            else if (isPaused) engine.togglePauseMode();
        }
        ui.drawPlayIcon({ playR.x + 16.0f, playR.y + playR.h * 0.5f }, 9.0f, isPlay ? Color::hex(0xFFFFFF) : Theme::accentEmerald);

        // Pause button
        const Rect pauseR{ capX + 82.0f, y + 2.0f, 36.0f, h - 4.0f };
        if (ui.button("tb_pause", pauseR, "", isPaused ? ButtonStyle::accent(Theme::accentAmber) : ButtonStyle{}))
            engine.togglePauseMode();
        ui.drawPauseIcon({ pauseR.center().x, pauseR.center().y }, 9.0f, isPaused ? Color::hex(0xFFFFFF) : Theme::textPrimary);

        // Step button
        const Rect stepR{ capX + 122.0f, y + 2.0f, 44.0f, h - 4.0f };
        if (ui.button("tb_step", stepR, "Step"))
            engine.stepSingleFrame();

        // Stop button
        const Rect stopR{ capX + 170.0f, y + 2.0f, 54.0f, h - 4.0f };
        ButtonStyle stopStyle = (!isEdit) ? ButtonStyle::accent(Theme::accentCrimson) : ButtonStyle{};
        if (ui.button("tb_stop", stopR, "  Stop", stopStyle))
            engine.stopPlayMode();
        ui.drawStopIcon({ stopR.x + 12.0f, stopR.y + stopR.h * 0.5f }, 7.0f, (!isEdit) ? Color::hex(0xFFFFFF) : Theme::accentCrimson);

        // Right group: Quick Workbench & Build Buttons
        f32 rx = r.right() - 10.0f;
        const f32 camW = 92.0f;
        rx -= camW;
        ui.dragFloat("tb_camspd", { rx, y + 2.0f, camW, h - 4.0f }, "Cam", engine.camera().moveSpeed, 0.2f, 1.0f, 40.0f, "%.1f");

        rx -= 76.0f;
        if (ui.button("tb_pkg", { rx, y, 70.0f, h }, "Package", ButtonStyle::accent(Theme::accentCyanDk)))
        {
            const auto outDir = engine.projectManager().info().rootDir / "Builds" / "StandaloneWindows64";
            auto res = engine.projectManager().packageStandaloneGame(outDir, engine.scene(), engine.assets());
            m_lastPackageOutDir = outDir;
            m_packageResultMsg  = res ? *res : ("Package failed: " + res.error());
            m_showPackagePopup  = true;
        }

        const bool building = engine.isCppBuildRunning();
        rx -= 84.0f;
        if (ui.button("tb_build", { rx, y, 78.0f, h }, building ? "Building.." : "Build C++",
            building ? ButtonStyle::accent(Theme::accentAmber) : ButtonStyle{}))
        {
            engine.triggerCppRebuildAsync();
            m_activeBottomTab = 8;
            showBottomDock = true;
        }

        rx -= 68.0f;
        const bool dxrOn = engine.renderer().isDxrSupported() && engine.renderer().settings().raytracingEnabled;
        if (ui.toggleButton("tb_dxr", { rx, y, 62.0f, h }, "DXR 1.1", dxrOn, Theme::accentCyan))
        {
            engine.renderer().settings().raytracingEnabled = !engine.renderer().settings().raytracingEnabled;
        }

        rx -= 64.0f;
        if (ui.button("tb_prism", { rx, y, 58.0f, h }, "Prism")) { m_activeBottomTab = 3; showBottomDock = true; }
        rx -= 72.0f;
        if (ui.button("tb_cond", { rx, y, 66.0f, h }, "Conduit")) { m_activeBottomTab = 2; showBottomDock = true; }
        rx -= 68.0f;
        if (ui.button("tb_scr", { rx, y, 62.0f, h }, "Scripts")) { m_activeBottomTab = 1; showBottomDock = true; }
    }

    // =========================================================================
    // Left Panel — Realm Outliner with Drag-Drop Reparenting & Context Menu
    // =========================================================================
    void EditorUI::drawHierarchyPanel(Engine& engine, ui::Rect r)
    {
        using namespace ui;
        auto& ui = *m_ui;

        ui.drawRect(r, Theme::bgPanel, 0.0f);
        ui.drawLine({ r.right() - 1.0f, r.y }, { r.right() - 1.0f, r.bottom() }, 1.0f, Theme::borderSubtle);

        // Panel Title Header
        const Rect hdr{ r.x, r.y, r.w, 30.0f };
        ui.drawRectGrad(hdr, Theme::bgHeaderTop, Theme::bgHeaderBot, 0.0f);
        ui.drawLine({ hdr.x, hdr.bottom() - 1.0f }, { hdr.right(), hdr.bottom() - 1.0f }, 1.0f, Theme::borderSubtle);
        ui.drawText({ hdr.x + 10.0f, hdr.y + 7.0f }, "REALM OUTLINER", FontId::Bold, Theme::textPrimary);

        char cntBuf[32];
        std::snprintf(cntBuf, sizeof(cntBuf), "%zu", engine.scene().registry().entityCount());
        const Rect cntPill{ hdr.right() - 62.0f, hdr.y + 6.0f, 30.0f, 18.0f };
        ui.drawRect(cntPill, Theme::bgPanelDeep, 4.0f, Theme::borderSubtle, 1.0f);
        ui.drawTextAligned(cntPill, cntBuf, FontId::Small, Theme::accentCyan, TextAlign::Center, 0.0f);

        if (ui.button("outliner_add", { hdr.right() - 28.0f, hdr.y + 5.0f, 22.0f, 20.0f }, "+", ButtonStyle::accent(Theme::accentCyanDk)))
        {
            engine.pushUndoSnapshot();
            const Vec3 p = engine.camera().position() + engine.camera().forward() * 5.0f;
            const auto e = engine.scene().spawnPrimitive(engine.assets(), "NewEntity", "Cube", "StoneAshlar", p);
            engine.setSelectedEntity(e);
        }

        // Drop onto Header to unparent
        if (m_draggedEntity.isValid() && hdr.contains(ui.mousePos()))
        {
            ui.drawRect(hdr, Theme::accentCyan.withAlpha(0.22f), 0.0f, Theme::accentCyan, 1.0f);
            if (ui.mouseReleased(0))
            {
                engine.pushUndoSnapshot();
                engine.scene().setParent(m_draggedEntity, ecs::kNullEntity, true);
                m_draggedEntity = ecs::kNullEntity;
            }
        }

        f32 y = hdr.bottom() + 6.0f;
        const f32 px = r.x + 8.0f;
        const f32 pw = r.w - 16.0f;

        // Directive Selector
        auto dirs = ClassRegistry::instance().listByCategory(ClassCategory::RealmDirective);
        std::vector<std::string> dirNames;
        i32 curDir = 0;
        for (usize i = 0; i < dirs.size(); ++i)
        {
            dirNames.push_back(dirs[i]->name);
            if (dirs[i]->name == engine.scene().directiveClassName()) curDir = static_cast<i32>(i);
        }
        if (!dirNames.empty())
        {
            if (ui.comboBox("out_directive", { px, y, pw, 22.0f }, "Directive", dirNames, curDir))
                engine.scene().setDirectiveClass(dirNames[static_cast<usize>(curDir)]);
            y += 26.0f;
        }

        // Filter Box
        ui.textInput("out_filter", { px, y, pw, 22.0f }, m_hierarchyFilter, "Filter entities...");
        y += 28.0f;

        // Scrollable Entity Tree
        const Rect treeRect{ r.x + 2.0f, y, r.w - 4.0f, (std::max)(40.0f, r.bottom() - y - 4.0f) };
        ui.drawRect(treeRect, Theme::bgPanelDeep, 4.0f, Theme::borderSubtle.withAlpha(0.5f), 1.0f);

        const auto roots = engine.scene().rootEntities();
        const f32 estHeight = static_cast<f32>(engine.scene().registry().entityCount()) * 24.0f + 40.0f;
        const f32 scrollY = ui.beginScrollArea("outliner_scroll", treeRect, estHeight);
        f32 curY = treeRect.y + 4.0f - scrollY;

        for (const auto root : roots)
        {
            drawEntityTreeRow(engine, root, 0, treeRect.x + 4.0f, curY, treeRect.w - 14.0f, treeRect);
        }

        ui.endScrollArea();

        // Clear drag state if mouse released anywhere else
        if (m_draggedEntity.isValid() && !ui.mouseDown(0))
        {
            m_draggedEntity = ecs::kNullEntity;
        }

        // Draw drag ghost pill while dragging an entity
        if (m_draggedEntity.isValid() && engine.scene().registry().isAlive(m_draggedEntity))
        {
            const auto* tg = engine.scene().registry().tryGet<ecs::TagComponent>(m_draggedEntity);
            const std::string lbl = std::string("Move: ") + (tg ? tg->name : "Entity");
            ui.setLayer(DrawLayer::Tooltip);
            ui.drawRect({ ui.mousePos().x + 12.0f, ui.mousePos().y + 10.0f, 175.0f, 22.0f },
                Theme::bgElevated.withAlpha(0.95f), 4.0f, Theme::accentCyan, 1.0f, 6.0f);
            ui.drawText({ ui.mousePos().x + 18.0f, ui.mousePos().y + 13.0f }, lbl, FontId::Small, Theme::accentCyan);
            ui.setLayer(DrawLayer::Base);
        }

        // Right-click Outliner Entity Context Menu
        const u64 ctxPopId = ui.makeId("outliner_ctx_menu");
        if (ui.isPopupOpen(ctxPopId) && m_ctxEntity.isValid() && engine.scene().registry().isAlive(m_ctxEntity))
        {
            const Vec2 anchor = ui.popupAnchor();
            const ecs::EntityId targetE = m_ctxEntity;
            ui.deferPopupDraw([this, &engine, ctxPopId, anchor, targetE]() {
                auto& u = *m_ui;
                const Rect popR{ std::clamp(anchor.x, 4.0f, u.screenWidth() - 196.0f),
                                 std::clamp(anchor.y, 4.0f, u.screenHeight() - 180.0f), 192.0f, 168.0f };
                u.registerPanelRect(popR);
                u.drawRect(popR, Theme::bgElevated, 6.0f, Theme::borderStrong, 1.0f, 12.0f);

                f32 cy = popR.y + 6.0f;
                auto item = [&](const char* label, std::function<void()> fn) {
                    const Rect rr{ popR.x + 4.0f, cy, popR.w - 8.0f, 24.0f };
                    const bool h = rr.contains(u.mousePos());
                    if (h) u.drawRect(rr, Theme::accentCyanDk.withAlpha(0.45f), 4.0f);
                    u.drawTextAligned(rr, label, FontId::Regular, h ? Color::hex(0xFFFFFF) : Theme::textPrimary, TextAlign::Left, 8.0f);
                    if (h && u.mousePressed(0)) { fn(); u.closePopup(ctxPopId); }
                    cy += 26.0f;
                };

                item("Focus Camera [F]", [&]() {
                    if (const auto* tr = engine.scene().registry().tryGet<ecs::TransformComponent>(targetE))
                        engine.camera().focusOn(tr->worldPosition, 6.0f);
                });
                item("Snap to Terrain [End]", [&]() { engine.snapEntityToGround(targetE); });
                item("Duplicate [Ctrl+D]", [&]() {
                    engine.pushUndoSnapshot();
                    engine.setSelectedEntity(engine.scene().duplicateEntity(targetE));
                });
                item("Save as .achprefab", [&]() {
                    const auto* tg = engine.scene().registry().tryGet<ecs::TagComponent>(targetE);
                    const std::string nm = (tg && !tg->name.empty()) ? tg->name : "Entity";
                    const auto outP = engine.projectManager().info().prefabsDir / (nm + ".achprefab");
                    (void)engine.projectManager().saveEntityAsPrefab(engine.scene(), engine.assets(), targetE, outP);
                });
                item("Unparent to Root", [&]() {
                    engine.pushUndoSnapshot();
                    engine.scene().setParent(targetE, ecs::kNullEntity, true);
                });
                item("Delete Entity [Del]", [&]() {
                    engine.pushUndoSnapshot();
                    if (engine.selectedEntity() == targetE) engine.setSelectedEntity(ecs::kNullEntity);
                    engine.scene().destroyEntity(targetE);
                });

                if (u.mousePressed(0) && !popR.contains(u.mousePos()))
                    u.closePopup(ctxPopId);
            });
        }
    }

    void EditorUI::drawEntityTreeRow(Engine& engine, ecs::EntityId entity, int depth, f32 x, f32& y, f32 w, const ui::Rect& viewRect)
    {
        using namespace ui;
        auto& ui  = *m_ui;
        auto& reg = engine.scene().registry();
        if (!reg.isAlive(entity)) return;

        const std::string filterLow = toLowerCopy(m_hierarchyFilter);
        if (!filterLow.empty() && !subtreeMatchesFilter(engine.scene(), entity, filterLow)) return;

        const auto* tag = reg.tryGet<ecs::TagComponent>(entity);
        const auto* tr  = reg.tryGet<ecs::TransformComponent>(entity);
        const bool hasChildren = tr && !tr->children.empty();

        const Rect row{ x, y, w, 22.0f };
        const bool visible = (row.bottom() >= viewRect.y - 24.0f && row.y <= viewRect.bottom() + 24.0f);

        const u64 expId = ui.makeId("out_exp_") ^ (static_cast<u64>(entity.index) * 2654435761ull);
        bool& expanded = ui.collapseState(expId, true);

        if (visible)
        {
            const bool selected = (engine.selectedEntity() == entity);
            const bool hov      = ui.isHovered(row);
            const bool isDropTarget = m_draggedEntity.isValid() && m_draggedEntity != entity && hov &&
                                      !isDescendantOf(engine.scene(), entity, m_draggedEntity);

            if (isDropTarget)
                ui.drawRect(row, Theme::accentCyan.withAlpha(0.28f), 4.0f, Theme::accentCyan, 1.0f);
            else if (selected)
                ui.drawRect(row, Theme::accentAmber.withAlpha(0.22f), 4.0f, Theme::accentAmber.withAlpha(0.75f), 1.0f);
            else if (hov)
                ui.drawRect(row, Theme::bgSurfaceHover.withAlpha(0.7f), 4.0f);

            const f32 indent = static_cast<f32>(depth) * 14.0f;
            if (hasChildren)
            {
                const Rect chevR{ row.x + indent, row.y, 16.0f, row.h };
                ui.drawChevron({ chevR.center().x, chevR.center().y }, 6.0f, expanded, Theme::textSecondary);
                if (ui.isHovered(chevR) && ui.mousePressed(0)) expanded = !expanded;
            }

            // Role Badge
            const char* badge = "EN";
            Color badgeCol = Theme::textMuted;
            if (const auto* vc = reg.tryGet<ecs::VesselComponent>(entity); vc && vc->instance)
            {
                const bool isAv = (vc->instance->classCategory() == ClassCategory::Avatar);
                badge    = isAv ? "AV" : "VS";
                badgeCol = isAv ? Theme::accentCyan : Theme::accentSky;
            }
            else if (reg.has<ecs::ScriptComponent>(entity))   { badge = "SC"; badgeCol = Theme::accentEmerald; }
            else if (reg.has<ecs::ConduitComponent>(entity))  { badge = "CN"; badgeCol = Theme::accentAmber; }
            else if (reg.has<ecs::LightComponent>(entity))    { badge = "LT"; badgeCol = Color::hex(0xFACC15); }
            else if (reg.has<ecs::NavAgentComponent>(entity)) { badge = "AI"; badgeCol = Theme::accentViolet; }
            else if (reg.has<ecs::AnimatorComponent>(entity)) { badge = "SK"; badgeCol = Color::hex(0xF472B6); }
            else if (reg.has<ecs::MotionTrackComponent>(entity)) { badge = "SQ"; badgeCol = Theme::accentCyan; }
            else if (reg.has<ecs::MeshRendererComponent>(entity)) { badge = "MS"; badgeCol = Theme::textSecondary; }

            const f32 bx = row.x + indent + 16.0f;
            const Rect badgeR{ bx, row.y + 3.0f, 22.0f, 16.0f };
            ui.drawRect(badgeR, badgeCol.withAlpha(0.18f), 3.0f, badgeCol.withAlpha(0.55f), 1.0f);
            ui.drawTextAligned(badgeR, badge, FontId::Small, badgeCol, TextAlign::Center, 0.0f);

            const std::string name = tag ? tag->name : "Entity";
            const Color nameCol = (tag && !tag->active) ? Theme::textMuted : (selected ? Color::hex(0xFFFFFF) : Theme::textPrimary);
            ui.drawTextClipped({ bx + 26.0f, row.y, (std::max)(16.0f, row.right() - (bx + 28.0f)), row.h },
                name, selected ? FontId::Bold : FontId::Regular, nameCol, 2.0f);

            if (hov)
            {
                if (ui.mousePressed(0) && ui.mousePos().x > row.x + indent + 14.0f)
                {
                    engine.setSelectedEntity(entity);
                    m_draggedEntity = entity;
                }
                if (ui.mouseDoubleClicked() && tr)
                {
                    engine.camera().focusOn(tr->worldPosition, 6.0f);
                }
                if (ui.mousePressed(1))
                {
                    engine.setSelectedEntity(entity);
                    m_ctxEntity = entity;
                    ui.openPopup(ui.makeId("outliner_ctx_menu"), ui.mousePos());
                }
                if (isDropTarget && ui.mouseReleased(0))
                {
                    engine.pushUndoSnapshot();
                    engine.scene().setParent(m_draggedEntity, entity, true);
                    m_draggedEntity = ecs::kNullEntity;
                }
            }
        }

        y += 23.0f;
        if (hasChildren && expanded)
        {
            for (const auto ch : tr->children)
            {
                drawEntityTreeRow(engine, ch, depth + 1, x, y, w, viewRect);
            }
        }
    }

    // =========================================================================
    // Viewport Frame, Floating Glassmorphic Shading Bar & 3D Orientation ViewCube
    // =========================================================================
    void EditorUI::drawViewportOverlays(Engine& engine, ui::Rect vp)
    {
        using namespace ui;
        auto& ui = *m_ui;
        ui.setLayer(DrawLayer::Overlay);

        // --- Viewport right-click context menu ---
        if (ui.mousePressed(1) && vp.contains(ui.mousePos()))
        {
            m_vpRbDown = true; m_vpRbDrag = false; m_vpRbDownPos = ui.mousePos();
        }
        if (m_vpRbDown && ui.mouseDown(1) && (ui.mousePos() - m_vpRbDownPos).length() > 4.0f)
            m_vpRbDrag = true;
        const u64 vpPopId = ui.makeId("viewport_ctx_menu");
        if (m_vpRbDown && ui.mouseReleased(1))
        {
            if (!m_vpRbDrag && vp.contains(ui.mousePos())) ui.openPopup(vpPopId, ui.mousePos());
            m_vpRbDown = false;
        }
        if (ui.isPopupOpen(vpPopId))
        {
            const Vec2 anchor = ui.popupAnchor();
            ui.deferPopupDraw([this, &engine, vpPopId, anchor]() {
                auto& u = *m_ui;
                const Rect popR{ std::clamp(anchor.x, 4.0f, u.screenWidth() - 230.0f),
                                 std::clamp(anchor.y, 4.0f, u.screenHeight() - 320.0f), 226.0f, 340.0f };
                u.registerPanelRect(popR);
                u.drawRect(popR, Theme::bgElevated, 8.0f, Theme::borderStrong, 1.5f, 16.0f);

                f32 cy = popR.y + 8.0f;
                const f32 itemH = 26.0f;
                const f32 padX = 12.0f;

                auto section = [&](const char* h) {
                    u.drawText({ popR.x + padX, cy + 3.0f }, h, FontId::Small, Theme::textMuted);
                    cy += 20.0f;
                    u.drawLine({ popR.x + padX, cy }, { popR.right() - padX, cy }, 1.0f, Theme::borderSubtle);
                    cy += 6.0f;
                };

                auto item = [&](const char* label, const char* shortcut, std::function<void()> fn, bool enabled = true) {
                    const Rect rr{ popR.x + 4.0f, cy, popR.w - 8.0f, itemH };
                    const bool h = enabled && rr.contains(u.mousePos());
                    if (h) u.drawRect(rr, Theme::accentCyanDk.withAlpha(0.50f), 5.0f);
                    else if (!enabled) u.drawRect(rr, Theme::bgSurface.withAlpha(0.3f), 5.0f);
                    u.drawTextAligned({ rr.x + padX, rr.y, rr.w - padX - 60.0f, rr.h },
                        label, FontId::Regular, enabled ? (h ? Color::hex(0xFFFFFF) : Theme::textPrimary) : Theme::textMuted, TextAlign::Left, 0.0f);
                    if (shortcut && shortcut[0])
                        u.drawTextAligned({ rr.x, rr.y, rr.w - padX, rr.h }, shortcut, FontId::Small, Theme::textMuted, TextAlign::Right, 0.0f);
                    if (enabled && h && u.mousePressed(0)) { fn(); u.closePopup(vpPopId); }
                    cy += itemH;
                };

                auto dropPos = [&]() {
                    Vec3 p = engine.camera().position() + engine.camera().forward() * 6.0f;
                    p.y = engine.scene().sampleGroundHeight(p.x, p.z);
                    return p;
                };

                const bool hasSel = engine.selectedEntity().isValid();

                // --- CREATE ---
                section("CREATE");
                item("Cube",          "", [&]() { engine.pushUndoSnapshot(); auto e = engine.scene().spawnPrimitive(engine.assets(), "Cube", "Cube", "BrushedGold", dropPos()); engine.setSelectedEntity(e); });
                item("Sphere",        "", [&]() { engine.pushUndoSnapshot(); auto e = engine.scene().spawnPrimitive(engine.assets(), "Sphere", "Sphere", "BrushedGold", dropPos()); engine.setSelectedEntity(e); });
                item("Cylinder",      "", [&]() { engine.pushUndoSnapshot(); auto e = engine.scene().spawnPrimitive(engine.assets(), "Cylinder", "Cylinder", "BrushedSteel", dropPos()); engine.setSelectedEntity(e); });
                item("Ancient Column","", [&]() { engine.pushUndoSnapshot(); auto e = engine.scene().spawnWorldProp(engine.assets(), "AncientColumn", "AncientColumn", dropPos()); engine.setSelectedEntity(e); });
                item("Stone Lantern", "", [&]() { engine.pushUndoSnapshot(); auto e = engine.scene().spawnWorldProp(engine.assets(), "Stone_Lantern", "StoneLantern", dropPos()); engine.setSelectedEntity(e); });
                item("Point Light",   "", [&]() {
                    engine.pushUndoSnapshot();
                    const auto e = engine.scene().createEntity("PointLight");
                    auto& tr = engine.scene().registry().get<ecs::TransformComponent>(e);
                    tr.position = dropPos();
                    auto& l = engine.scene().registry().emplace<ecs::LightComponent>(e);
                    l.type = ecs::LightType::Point; l.color = { 1.0f, 0.85f, 0.55f }; l.intensity = 18.0f; l.range = 16.0f;
                    engine.scene().updateWorldTransforms();
                    engine.setSelectedEntity(e);
                });
                cy += 6.0f;

                // --- TRANSFORM ---
                section("TRANSFORM");
                item("Focus Camera",   "F", [&]() { if (hasSel) { if (const auto* tr = engine.scene().registry().tryGet<ecs::TransformComponent>(engine.selectedEntity())) engine.camera().focusOn(tr->worldPosition, 6.0f); } }, hasSel);
                item("Snap to Ground", "End", [&]() { if (hasSel) engine.snapEntityToGround(engine.selectedEntity()); }, hasSel);
                item("Duplicate",      "Ctrl+D", [&]() { if (hasSel) { engine.pushUndoSnapshot(); engine.setSelectedEntity(engine.scene().duplicateEntity(engine.selectedEntity())); } }, hasSel);
                item("Delete",         "Del", [&]() { if (hasSel) { engine.pushUndoSnapshot(); auto e = engine.selectedEntity(); engine.setSelectedEntity(ecs::kNullEntity); engine.scene().destroyEntity(e); } }, hasSel);
                cy += 6.0f;

                // --- VIEW ---
                section("VIEW");
                item("Toggle Wireframe", "Z", [&]() { engine.renderer().settings().wireframeMode = !engine.renderer().settings().wireframeMode; });
                item("Reset Camera", "", [&]() { engine.camera().reset(); });
                item("Orbit Selected", "", [&]() { if (hasSel) { if (const auto* tr = engine.scene().registry().tryGet<ecs::TransformComponent>(engine.selectedEntity())) engine.camera().focusOn(tr->worldPosition, 10.0f); } }, hasSel);

                if (u.mousePressed(0) && !popR.contains(u.mousePos())) u.closePopup(vpPopId);
            });
        }

        // Viewport Accent Border
        Color borderCol = Theme::borderSubtle;
        if (engine.mode() == EngineMode::Play)                        borderCol = Theme::accentEmerald;
        else if (engine.mode() == EngineMode::Paused)                 borderCol = Theme::accentAmber;
        else if (engine.toolMode() == EditorToolMode::LandscapeSculpt)borderCol = Theme::accentAmber;
        else if (engine.toolMode() == EditorToolMode::FoliagePaint)   borderCol = Theme::accentEmerald;
        ui.drawRect(vp, Theme::transparent, 2.0f, borderCol, (engine.mode() != EngineMode::Edit || engine.toolMode() != EditorToolMode::Select) ? 2.0f : 1.0f);

        if (showViewportHud && vp.w > 340.0f && vp.h > 180.0f)
        {
            // Top-Left Floating Glassmorphic Camera & Shading Bar
            const Rect bar{ vp.x + 10.0f, vp.y + 10.0f, (std::min)(438.0f, vp.w - 118.0f), 30.0f };
            ui.registerPanelRect(bar);
            ui.drawRect(bar, Theme::bgPanel.withAlpha(0.84f), 6.0f, Theme::borderStrong.withAlpha(0.85f), 1.0f, 8.0f);

            f32 bx = bar.x + 6.0f;
            const f32 by = bar.y + 4.0f;

            // Camera View Selector
            static const std::vector<std::string> kCamViews = { "Perspective", "Front (+Z)", "Back (-Z)", "Right (+X)", "Left (-X)", "Top (+Y)" };
            i32 camSel = 0;
            if (ui.comboBox("vp_camview", { bx, by, 108.0f, 22.0f }, "", kCamViews, camSel))
            {
                Vec3 focus{ 0.0f, 1.5f, 2.0f };
                if (engine.selectedEntity().isValid())
                {
                    if (const auto* tr = engine.scene().registry().tryGet<ecs::TransformComponent>(engine.selectedEntity()))
                        focus = tr->worldPosition;
                }
                const f32 dist = 12.0f;
                if (camSel == 0) engine.camera().reset();
                else if (camSel == 1) engine.camera().lookAt(focus + Vec3{ 0, 1.5f, -dist }, focus);
                else if (camSel == 2) engine.camera().lookAt(focus + Vec3{ 0, 1.5f,  dist }, focus);
                else if (camSel == 3) engine.camera().lookAt(focus + Vec3{  dist, 1.5f, 0 }, focus);
                else if (camSel == 4) engine.camera().lookAt(focus + Vec3{ -dist, 1.5f, 0 }, focus);
                else if (camSel == 5) engine.camera().lookAt(focus + Vec3{ 0, dist + 4.0f, -0.5f }, focus);
            }
            bx += 114.0f;

            // Shading / G-Buffer / DXR / Volumetric / Meshlet Debug View Selector
            static const std::vector<std::string> kShadingModes = {
                "Lit + DXR 1.1", "Wireframe", "Albedo", "World Normals", "Roughness",
                "Metallic", "Shadows", "CSM Cascades", "Screen GTAO",
                "DXR RT Shadows", "DXR RT AO", "DXR Sky Bounce", "Volumetric Fog", "DXR Reflections",
                "Meshlet Clusters", "Meshlet LOD"
            };
            i32 shIdx = engine.renderer().settings().wireframeMode ? 1 : static_cast<i32>(engine.renderer().settings().debugViewMode);
            if (!engine.renderer().settings().wireframeMode && shIdx >= 1) shIdx += 1;
            if (shIdx >= static_cast<i32>(kShadingModes.size())) shIdx = 0;

            if (ui.comboBox("vp_shading", { bx, by, 146.0f, 22.0f }, "", kShadingModes, shIdx))
            {
                if (shIdx == 0) { engine.renderer().settings().wireframeMode = false; engine.renderer().settings().debugViewMode = DebugViewMode::Lit; }
                else if (shIdx == 1) { engine.renderer().settings().wireframeMode = true; engine.renderer().settings().debugViewMode = DebugViewMode::Lit; }
                else { engine.renderer().settings().wireframeMode = false; engine.renderer().settings().debugViewMode = static_cast<DebugViewMode>(shIdx - 1); }
            }
            bx += 152.0f;

            // Live Tool / Scene Badge
            const char* modeLbl = (engine.toolMode() == EditorToolMode::LandscapeSculpt)
                ? "SCULPT ACTIVE (LMB)"
                : (engine.toolMode() == EditorToolMode::FoliagePaint ? "FOLIAGE (Shift=Erase)" : "RMB Fly | Alt+LMB Orbit");
            const Color modeCol = (engine.toolMode() == EditorToolMode::LandscapeSculpt)
                ? Theme::accentAmber
                : (engine.toolMode() == EditorToolMode::FoliagePaint ? Theme::accentEmerald : Theme::textSecondary);
            ui.drawTextClipped({ bx, by, (std::max)(20.0f, bar.right() - bx - 6.0f), 22.0f }, modeLbl, FontId::Small, modeCol, 2.0f);

            // Top-Right Interactive 3D Orientation ViewCube / Axis Gizmo
            drawOrientationViewCube(engine, vp);
        }

        ui.setLayer(DrawLayer::Base);
    }

    void EditorUI::drawOrientationViewCube(Engine& engine, ui::Rect vp)
    {
        using namespace ui;
        auto& ui = *m_ui;

        const f32 radius = 38.0f;
        const Vec2 center{ vp.right() - radius - 14.0f, vp.y + radius + 14.0f };
        const Rect hitR{ center.x - radius - 4.0f, center.y - radius - 4.0f, (radius + 4.0f) * 2.0f, (radius + 4.0f) * 2.0f };
        ui.registerPanelRect(hitR);

        // Translucent dark orb backing
        ui.drawCircle(center, radius + 2.0f, Theme::bgPanel.withAlpha(0.78f), Theme::borderStrong.withAlpha(0.75f), 1.0f, 4.0f);

        const Vec3 camR = engine.camera().right();
        const Vec3 camU = engine.camera().up();
        const Vec3 camF = engine.camera().forward();

        struct AxisDot
        {
            Vec3 worldDir;
            const char* label;
            Color col;
            bool positive;
            Vec2 screenPos;
            f32 depth;
        };

        std::array<AxisDot, 6> axes = {{
            { {  1,  0,  0 }, "X",  Color::hex(0xEF4444), true,  {}, 0.0f },
            { { -1,  0,  0 }, "-X", Color::hex(0x7F1D1D), false, {}, 0.0f },
            { {  0,  1,  0 }, "Y",  Color::hex(0x22C55E), true,  {}, 0.0f },
            { {  0, -1,  0 }, "-Y", Color::hex(0x14532D), false, {}, 0.0f },
            { {  0,  0,  1 }, "Z",  Color::hex(0x38BDF8), true,  {}, 0.0f },
            { {  0,  0, -1 }, "-Z", Color::hex(0x0C4A6E), false, {}, 0.0f }
        }};

        const f32 arm = radius - 11.0f;
        for (auto& a : axes)
        {
            const f32 px = Vec3::dot(a.worldDir, camR);
            const f32 py = Vec3::dot(a.worldDir, camU);
            const f32 pz = Vec3::dot(a.worldDir, camF);
            a.screenPos  = { center.x + px * arm, center.y - py * arm };
            a.depth      = pz; // larger depth = further away
        }

        std::sort(axes.begin(), axes.end(), [](const AxisDot& a, const AxisDot& b) { return a.depth > b.depth; });

        Vec3 focus{ 0.0f, 1.5f, 2.0f };
        if (engine.selectedEntity().isValid())
        {
            if (const auto* tr = engine.scene().registry().tryGet<ecs::TransformComponent>(engine.selectedEntity()))
                focus = tr->worldPosition;
        }
        const f32 camDist = (std::max)(4.0f, (engine.camera().position() - focus).length());

        for (const auto& a : axes)
        {
            if (a.positive) ui.drawLine(center, a.screenPos, 2.2f, a.col.withAlpha(0.85f));
            const f32 dotR = a.positive ? 9.5f : 6.5f;
            const bool hov = (ui.mousePos() - a.screenPos).lengthSq() <= (dotR + 3.0f) * (dotR + 3.0f);
            ui.drawCircle(a.screenPos, hov ? (dotR + 1.5f) : dotR,
                hov ? a.col.brighten(1.25f) : a.col,
                a.positive ? Color::hex(0xFFFFFF).withAlpha(0.65f) : Theme::borderSubtle, 1.0f, hov ? 3.0f : 0.0f);

            if (a.positive || hov)
            {
                ui.drawTextAligned({ a.screenPos.x - 10.0f, a.screenPos.y - 8.0f, 20.0f, 16.0f },
                    a.label, FontId::Small, Color::hex(0xFFFFFF), TextAlign::Center, 0.0f);
            }
            if (hov)
            {
                ui.setCursor(CursorShape::Hand);
                if (ui.mousePressed(0))
                {
                    Vec3 dir = a.worldDir;
                    if (std::abs(dir.y) > 0.9f) dir = (dir + Vec3{ 0.0f, 0.0f, -0.06f }).normalized();
                    engine.camera().lookAt(focus + dir * camDist, focus);
                }
            }
        }
    }

    // =========================================================================
    // General-Purpose Play Mode HUD Host
    // Delegates custom game UI cleanly to RealmDirective::onDrawGameHud(...) so
    // AcheronCore stays 100% genre-agnostic while games/samples own their HUD!
    // =========================================================================
    void EditorUI::drawPlayModeHud(Engine& engine, ui::Rect vp)
    {
        using namespace ui;
        auto& ui = *m_ui;
        ui.setLayer(DrawLayer::Overlay);

        auto* dir = engine.scene().directive();
        if (dir && dir->onDrawGameHud(engine, ui, vp))
        {
            ui.setLayer(DrawLayer::Base);
            return;
        }

        // Minimal neutral engine fallback HUD for blank/custom games without a custom HUD override
        const std::string obj = (dir && !dir->hudState().objectiveText.empty()) ? dir->hudState().objectiveText : "Explore the World";
        const f32 desiredW = (std::max)(420.0f, ui.fonts().measureText(FontId::Small, obj).x + 44.0f);
        const f32 cardW = std::clamp(desiredW, 420.0f, (std::max)(420.0f, vp.w - 32.0f));
        const Rect topCard{ vp.x + (vp.w - cardW) * 0.5f, vp.y + 12.0f, cardW, 54.0f };
        ui.drawRect(topCard, Theme::bgPanel.withAlpha(0.84f), 8.0f, Theme::accentCyan.withAlpha(0.65f), 1.0f, 10.0f);

        char titleBuf[160];
        if (dir && dir->hudState().showScore)
            std::snprintf(titleBuf, sizeof(titleBuf), "%s  |  SCORE: %d", dir->hudState().directiveTitle.c_str(), dir->hudState().score);
        else
            std::snprintf(titleBuf, sizeof(titleBuf), "%s", (dir && !dir->hudState().directiveTitle.empty()) ? dir->hudState().directiveTitle.c_str() : "PLAY MODE");
        ui.drawTextAligned({ topCard.x + 12.0f, topCard.y + 6.0f, topCard.w - 24.0f, 22.0f },
            titleBuf, FontId::Bold, Theme::accentCyan, TextAlign::Center, 0.0f);

        ui.pushClipRect(topCard.inset(8.0f, 4.0f));
        ui.drawTextAligned({ topCard.x + 12.0f, topCard.y + 29.0f, topCard.w - 24.0f, 20.0f },
            obj, FontId::Small, Theme::textSecondary, TextAlign::Center, 0.0f);
        ui.popClipRect();

        if (dir && dir->hudState().bannerTimer > 0.0f && !dir->hudState().bannerText.empty())
        {
            const f32 txtW = ui.fonts().measureText(FontId::Bold, dir->hudState().bannerText).x;
            const f32 bw = std::clamp(txtW + 44.0f, 320.0f, (std::max)(320.0f, vp.w - 40.0f));
            const Rect banR{ vp.x + (vp.w - bw) * 0.5f, topCard.bottom() + 10.0f, bw, 34.0f };
            ui.drawRect(banR, Theme::accentAmberDk.withAlpha(0.92f), 7.0f, Theme::accentAmber, 1.5f, 10.0f);
            ui.drawTextAligned(banR, dir->hudState().bannerText, FontId::Bold, Color::hex(0xFFFFFF), TextAlign::Center, 0.0f);
        }

        if (const ecs::EntityId playerId = engine.scene().findPrimaryAvatar(); playerId.isValid())
        {
            if (const auto* vc = engine.scene().registry().tryGet<ecs::VesselComponent>(playerId); vc && vc->instance)
            {
                if (const auto* avatar = dynamic_cast<const Avatar*>(vc->instance.get()); avatar && avatar->hasNearbyInteractable())
                {
                    const std::string& prompt = avatar->activeInteractPrompt();
                    const f32 pw = std::clamp(ui.fonts().measureText(FontId::Bold, prompt).x + 40.0f, 220.0f, 460.0f);
                    const Rect pRect{ vp.x + (vp.w - pw) * 0.5f, vp.bottom() - 88.0f, pw, 34.0f };
                    ui.drawRect(pRect, Theme::bgPanel.withAlpha(0.90f), 8.0f, Theme::accentAmber, 1.5f, 10.0f);
                    ui.drawTextAligned(pRect, prompt, FontId::Bold, Color::hex(0xFFFFFF), TextAlign::Center, 0.0f);
                }
            }
        }

        const f32 barW = (std::min)(540.0f, vp.w - 32.0f);
        const Rect ctrlR{ vp.x + (vp.w - barW) * 0.5f, vp.bottom() - 34.0f, barW, 24.0f };
        ui.drawRect(ctrlR, Theme::bgPanelDeep.withAlpha(0.82f), 6.0f, Theme::borderStrong, 1.0f);
        ui.drawTextAligned(ctrlR,
            "WASD Move | Shift Sprint | Space Jump | C Crouch | RMB Look | V Cam | ESC Stop",
            FontId::Small, Theme::textSecondary, TextAlign::Center, 0.0f);

        ui.setLayer(DrawLayer::Base);
    }

    // =========================================================================
    // Studio Modals (Controls Guide & Standalone Game Packager)
    // =========================================================================
    void EditorUI::drawModals(Engine& engine)
    {
        using namespace ui;
        auto& ui = *m_ui;

        if (showControlsPopup)
        {
            ui.deferPopupDraw([this]() {
                auto& u = *m_ui;
                const Rect modal{ (u.screenWidth() - 540.0f) * 0.5f, (u.screenHeight() - 360.0f) * 0.5f, 540.0f, 360.0f };
                u.drawRect({ 0, 0, u.screenWidth(), u.screenHeight() }, Color::rgba(0, 0, 0, 0.55f));
                u.registerPanelRect(modal);
                u.drawRect(modal, Theme::bgPanel, 8.0f, Theme::accentCyan, 1.5f, 16.0f);

                u.drawText({ modal.x + 18.0f, modal.y + 14.0f }, "Acheron Studio 15.0 — Controls & Hotkeys", FontId::Bold, Theme::accentCyan);
                u.drawLine({ modal.x + 14.0f, modal.y + 40.0f }, { modal.right() - 14.0f, modal.y + 40.0f }, 1.0f, Theme::borderSubtle);

                static constexpr const char* kLines[] = {
                    "RMB + WASD / Q E : Fly Studio Camera (Mouse Wheel changes speed)",
                    "Alt + LMB Drag   : Orbit Studio Camera around Focus",
                    "W / E / R        : Move / Rotate / Scale Transform Gizmo",
                    "F / End          : Focus Camera on Selected / Snap Selected to Terrain",
                    "Ctrl+1..4 / 1..4 : Save / Recall Camera Bookmarks (Edit Mode)",
                    "F5 / F11 / F12   : Live Reload HLSL / Clean Viewport / Screenshot",
                    "Play: WASD/Shift : Move, Sprint, Jump (Space), Crouch (C), Look (RMB)",
                    "Play: 1-4        : Sample Party Switcher / Loadout (in Sample Realms)",
                    "Play: E / Q / L  : Sample Skills, Interactables & Dynamic Lights",
                    "Play: V / ESC    : Toggle Camera View / Return to Studio Edit Mode"
                };
                f32 ly = modal.y + 52.0f;
                for (const char* ln : kLines)
                {
                    u.drawText({ modal.x + 18.0f, ly }, ln, FontId::Regular, Theme::textPrimary);
                    ly += 23.0f;
                }

                if (u.button("close_ctrl_modal", { modal.right() - 104.0f, modal.bottom() - 38.0f, 88.0f, 26.0f }, "Close", ButtonStyle::accent(Theme::accentCyanDk)))
                    showControlsPopup = false;
            });
        }

        if (m_showPackagePopup)
        {
            ui.deferPopupDraw([this, &engine]() {
                auto& u = *m_ui;
                const Rect modal{ (u.screenWidth() - 560.0f) * 0.5f, (u.screenHeight() - 210.0f) * 0.5f, 560.0f, 210.0f };
                u.drawRect({ 0, 0, u.screenWidth(), u.screenHeight() }, Color::rgba(0, 0, 0, 0.55f));
                u.registerPanelRect(modal);
                u.drawRect(modal, Theme::bgPanel, 8.0f, Theme::accentEmerald, 1.5f, 16.0f);

                u.drawText({ modal.x + 18.0f, modal.y + 16.0f }, "Standalone Windows x64 Game Packager", FontId::Bold, Theme::accentEmerald);
                u.drawLine({ modal.x + 14.0f, modal.y + 42.0f }, { modal.right() - 14.0f, modal.y + 42.0f }, 1.0f, Theme::borderSubtle);

                u.drawTextClipped({ modal.x + 18.0f, modal.y + 58.0f, modal.w - 36.0f, 24.0f },
                    m_packageResultMsg, FontId::Regular, Theme::textPrimary, 0.0f);
                u.drawTextClipped({ modal.x + 18.0f, modal.y + 92.0f, modal.w - 36.0f, 22.0f },
                    "Output: " + m_lastPackageOutDir.string(), FontId::Mono, Theme::textSecondary, 0.0f);

                if (u.button("pkg_reveal", { modal.x + 18.0f, modal.bottom() - 42.0f, 150.0f, 28.0f }, "Reveal in Explorer", ButtonStyle::accent(Theme::accentCyanDk)))
                    engine.projectManager().revealInExplorer(m_lastPackageOutDir);
                if (u.button("pkg_close", { modal.right() - 104.0f, modal.bottom() - 42.0f, 86.0f, 28.0f }, "Done"))
                    m_showPackagePopup = false;
            });
        }
    }
}
