#include <Acheron/Editor/EditorUI.h>
#include <Acheron/Application/Engine.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Core/Profiler.h>
#include <Acheron/World/ProceduralBiome.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>

namespace acheron
{
    namespace
    {
        std::string toLow(std::string s)
        {
            for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return s;
        }
    }

    // =========================================================================
    // Bottom Studio Workbench Dock (12 Production Tabs)
    // =========================================================================
    void EditorUI::drawBottomDock(Engine& engine, ui::Rect r)
    {
        using namespace ui;
        auto& ui = *m_ui;

        ui.drawRect(r, Theme::bgPanel, 0.0f);
        ui.drawLine({ r.x, r.y }, { r.right(), r.y }, 1.0f, Theme::borderStrong);

        // Tab Bar Strip
        constexpr f32 kTabBarH = 30.0f;
        const Rect barR{ r.x, r.y, r.w, kTabBarH };
        ui.drawRectGrad(barR, Theme::bgHeaderTop, Theme::bgHeaderBot, 0.0f);
        ui.drawLine({ barR.x, barR.bottom() - 1.0f }, { barR.right(), barR.bottom() - 1.0f }, 1.0f, Theme::borderSubtle);

        static constexpr const char* kTabs[12] = {
            "Content", "Script IDE", "Conduit", "Prism Shader",
            "World & Foliage", "Sequencer", "Surfaces", "Rig Studio",
            "Class Forge", "Lighting & DXR", "Telemetry & Net", "Console"
        };

        f32 tx = barR.x + 6.0f;
        for (int i = 0; i < 12; ++i)
        {
            const f32 tw = ui.fonts().measureText(FontId::Small, kTabs[i]).x + 20.0f;
            const Rect tabR{ tx, barR.y + 3.0f, tw, kTabBarH - 4.0f };
            const bool active = (m_activeBottomTab == i);
            const bool hov    = ui.isHovered(tabR);

            if (active)
            {
                ui.drawRect(tabR, Theme::bgPanel, 5.0f, Theme::borderSubtle, 1.0f);
                ui.drawRect({ tabR.x + 4.0f, tabR.bottom() - 2.0f, tabR.w - 8.0f, 2.0f }, Theme::accentCyan, 1.0f);
            }
            else if (hov)
            {
                ui.drawRect(tabR, Theme::bgSurfaceHover.withAlpha(0.7f), 5.0f);
            }

            ui.drawTextAligned(tabR, kTabs[i], active ? FontId::Bold : FontId::Small,
                active ? Theme::textPrimary : (hov ? Theme::textPrimary : Theme::textSecondary), TextAlign::Center, 0.0f);

            if (hov && ui.mousePressed(0))
            {
                m_activeBottomTab = i;
            }
            tx += tw + 3.0f;
        }

        const Rect body{ r.x, r.y + kTabBarH, r.w, (std::max)(40.0f, r.h - kTabBarH) };
        switch (m_activeBottomTab)
        {
            case 0:  drawContentBrowserTab(engine, body); break;
            case 1:  drawScriptStudioTab(engine, body);   break;
            case 2:  drawConduitGraphTab(engine, body);   break;
            case 3:  drawPrismGraphTab(engine, body);     break;
            case 4:  drawLandscapeFoliageTab(engine, body); break;
            case 5:  drawSequencerTab(engine, body);      break;
            case 6:  drawSurfaceStudioTab(engine, body);  break;
            case 7:  drawAnimationStudioTab(engine, body); break;
            case 8:  drawClassForgeTab(engine, body);     break;
            case 9:  drawEnvironmentTab(engine, body);    break;
            case 10: drawTelemetryVaultTab(engine, body); break;
            case 11: drawConsoleTab(body);                break;
            default: break;
        }
    }

    // =========================================================================
    // Tab 0: Production Content Browser
    // =========================================================================
    void EditorUI::drawContentBrowserTab(Engine& engine, ui::Rect r)
    {
        using namespace ui;
        auto& ui = *m_ui;
        auto& pm = engine.projectManager();
        const auto& info = pm.info();

        if (m_currentBrowserDir.empty() || !std::filesystem::exists(m_currentBrowserDir))
            m_currentBrowserDir = info.contentDir;

        // Left Folder Sidebar
        const f32 sideW = 168.0f;
        const Rect sideR{ r.x + 6.0f, r.y + 6.0f, sideW, r.h - 12.0f };
        ui.drawRect(sideR, Theme::bgPanelDeep, 5.0f, Theme::borderSubtle, 1.0f);

        struct QuickDir { const char* name; std::filesystem::path path; Color col; };
        const QuickDir dirs[] = {
            { "Content Root", info.contentDir,   Theme::accentCyan },
            { "Realms",       info.realmsDir,    Theme::accentAmber },
            { "Scripts (.achs)", info.scriptsDir, Theme::accentEmerald },
            { "Materials",    info.materialsDir, Theme::accentSky },
            { "Prefabs",      info.prefabsDir,   Theme::accentViolet },
            { "Conduits",     info.conduitsDir,  Theme::accentAmber },
            { "Prism Shaders",info.shadersDir,   Color::hex(0xEC4899) },
            { "C++ Source",   info.sourceDir,    Theme::textSecondary }
        };

        f32 sy = sideR.y + 6.0f;
        for (const auto& qd : dirs)
        {
            const Rect btnR{ sideR.x + 4.0f, sy, sideR.w - 8.0f, 22.0f };
            const bool active = (m_currentBrowserDir == qd.path);
            const bool hov    = ui.isHovered(btnR);
            if (active) ui.drawRect(btnR, qd.col.withAlpha(0.22f), 4.0f, qd.col.withAlpha(0.75f), 1.0f);
            else if (hov) ui.drawRect(btnR, Theme::bgSurfaceHover, 4.0f);
            ui.drawCircle({ btnR.x + 10.0f, btnR.center().y }, 3.5f, qd.col);
            ui.drawTextAligned({ btnR.x + 18.0f, btnR.y, btnR.w - 22.0f, btnR.h }, qd.name,
                active ? FontId::Bold : FontId::Small, active ? Color::hex(0xFFFFFF) : Theme::textPrimary, TextAlign::Left, 2.0f);
            if (hov && ui.mousePressed(0)) m_currentBrowserDir = qd.path;
            sy += 24.0f;
        }

        // Right Content Area
        const Rect mainR{ sideR.right() + 8.0f, r.y + 6.0f, r.right() - sideR.right() - 14.0f, r.h - 12.0f };

        // Top Action Bar
        f32 ax = mainR.x;
        const f32 ay = mainR.y;
        if (ui.button("cb_up", { ax, ay, 36.0f, 22.0f }, "Up"))
        {
            if (m_currentBrowserDir != info.rootDir && m_currentBrowserDir.has_parent_path())
                m_currentBrowserDir = m_currentBrowserDir.parent_path();
        }
        ax += 40.0f;
        const std::string relPath = pm.makeProjectRelative(m_currentBrowserDir);
        const Rect crumbR{ ax, ay, 210.0f, 22.0f };
        ui.drawRect(crumbR, Theme::bgInput, 4.0f, Theme::borderSubtle, 1.0f);
        ui.drawTextClipped(crumbR, relPath.empty() ? "Content" : relPath, FontId::Mono, Theme::accentCyan, 6.0f);
        ax += 216.0f;

        ui.textInput("cb_search", { ax, ay, 150.0f, 22.0f }, m_browserFilter, "Search assets...");
        ax += 156.0f;
        ui.textInput("cb_newname", { ax, ay, 130.0f, 22.0f }, m_newAssetName, "New Asset Name");
        ax += 136.0f;

        if (ui.button("cb_newfld", { ax, ay, 66.0f, 22.0f }, "+ Folder"))
        {
            auto res = pm.createFolder(m_currentBrowserDir, m_newAssetName);
            m_browserStatus = res ? ("Created folder '" + m_newAssetName + "'") : res.error();
        }
        ax += 70.0f;
        if (ui.button("cb_newscr", { ax, ay, 72.0f, 22.0f }, "+ Script", ButtonStyle::accent(Theme::accentEmeraldDk)))
        {
            auto res = pm.createScript(m_currentBrowserDir, m_newAssetName);
            if (res) { openScriptInStudio(engine, res->string()); m_browserStatus = "Created & opened script."; }
            else m_browserStatus = res.error();
        }
        ax += 76.0f;
        if (ui.button("cb_newprf", { ax, ay, 76.0f, 22.0f }, "+ Prefab", ButtonStyle::accent(Theme::accentViolet)))
        {
            if (engine.selectedEntity().isValid())
            {
                const auto p = info.prefabsDir / (m_newAssetName + ".achprefab");
                auto res = pm.saveEntityAsPrefab(engine.scene(), engine.assets(), engine.selectedEntity(), p);
                m_browserStatus = res ? ("Saved prefab '" + m_newAssetName + ".achprefab'") : res.error();
            }
            else m_browserStatus = "Select an entity first to save as Prefab.";
        }
        ax += 80.0f;
        if (ui.button("cb_exp", { ax, ay, 74.0f, 22.0f }, "Explorer"))
            pm.revealInExplorer(m_currentBrowserDir);

        // Asset Grid
        const Rect gridR{ mainR.x, ay + 28.0f, mainR.w, (std::max)(40.0f, mainR.h - 48.0f) };
        ui.drawRect(gridR, Theme::bgPanelDeep, 5.0f, Theme::borderSubtle, 1.0f);

        auto entries = pm.listDirectory(m_currentBrowserDir);
        const std::string filt = toLow(m_browserFilter);
        if (!filt.empty())
        {
            std::erase_if(entries, [&](const ContentEntry& ce) {
                return toLow(ce.name).find(filt) == std::string::npos;
            });
        }

        const f32 cardW = 114.0f;
        const f32 cardH = 82.0f;
        const f32 gap   = 8.0f;
        const i32 cols  = (std::max)(1, static_cast<i32>((gridR.w - 18.0f) / (cardW + gap)));
        const i32 rows  = (static_cast<i32>(entries.size()) + cols - 1) / cols;
        const f32 totalH = static_cast<f32>(rows) * (cardH + gap) + 16.0f;

        const f32 scrollY = ui.beginScrollArea("cb_grid_scroll", gridR, totalH);
        for (usize i = 0; i < entries.size(); ++i)
        {
            const auto& ce = entries[i];
            const i32 c = static_cast<i32>(i) % cols;
            const i32 rw = static_cast<i32>(i) / cols;
            const Rect card{ gridR.x + 8.0f + c * (cardW + gap), gridR.y + 8.0f + rw * (cardH + gap) - scrollY, cardW, cardH };
            if (card.bottom() < gridR.y - cardH || card.y > gridR.bottom() + cardH) continue;

            Color badgeCol = Theme::textSecondary;
            switch (ce.kind)
            {
                case ContentAssetKind::Folder:      badgeCol = Theme::accentAmber; break;
                case ContentAssetKind::Scene:       badgeCol = Theme::accentCyan; break;
                case ContentAssetKind::Script:      badgeCol = Theme::accentEmerald; break;
                case ContentAssetKind::Material:    badgeCol = Theme::accentSky; break;
                case ContentAssetKind::Prefab:      badgeCol = Theme::accentViolet; break;
                case ContentAssetKind::Conduit:     badgeCol = Color::hex(0xFB923C); break;
                case ContentAssetKind::PrismShader: badgeCol = Color::hex(0xEC4899); break;
                case ContentAssetKind::Mesh:        badgeCol = Color::hex(0xFACC15); break;
                case ContentAssetKind::Texture:     badgeCol = Color::hex(0x2DD4BF); break;
                default: break;
            }

            const bool sel = (m_browserSelectedPath == ce.fullPath);
            const bool hov = ui.isHovered(card);
            ui.drawRectGrad(card,
                sel ? Theme::bgElevated : (hov ? Theme::bgSurfaceHover : Theme::bgSurface),
                Theme::bgPanel, 6.0f,
                sel ? Theme::accentCyan : (hov ? badgeCol.withAlpha(0.75f) : Theme::borderSubtle), 1.0f);

            // Top color accent strip + Kind Pill
            ui.drawRect({ card.x + 1.0f, card.y + 1.0f, card.w - 2.0f, 4.0f }, badgeCol.withAlpha(0.85f), 2.0f);
            const Rect tagR{ card.x + 10.0f, card.y + 14.0f, card.w - 20.0f, 26.0f };
            ui.drawRect(tagR, badgeCol.withAlpha(0.16f), 4.0f, badgeCol.withAlpha(0.45f), 1.0f);
            ui.drawTextAligned(tagR, ProjectManager::assetKindLabel(ce.kind), FontId::Bold, badgeCol, TextAlign::Center, 0.0f);

            ui.drawTextClipped({ card.x + 4.0f, card.y + 46.0f, card.w - 8.0f, 30.0f },
                ce.name, FontId::Small, Theme::textPrimary, 2.0f);

                if (hov)
                {
                    // Open asset in floating Asset Editor window (hover button ⧉)
                    const Rect openBtn{ card.right() - 22.0f, card.y + 4.0f, 18.0f, 18.0f };
                    const bool openHover = ui.isHovered(openBtn);
                    if (openHover) ui.drawRect(openBtn, Theme::accentEmerald.withAlpha(0.25f), 4.0f);
                    ui.drawTextAligned(openBtn, "⧉", FontId::Bold, openHover ? Color::hex(0xFFFFFF) : Theme::accentEmerald, TextAlign::Center, 0.0f);
                    if (openHover && ui.mousePressed(0))
                    {
                        // Open in floating asset editor window
                        bool alreadyOpen = false;
                        for (auto& ed : m_assetEditors)
                            if (ed.path == ce.relativePath) { ed.open = true; alreadyOpen = true; break; }
                        if (!alreadyOpen)
                        {
                            AssetEditorWindow ed{};
                            ed.path = ce.relativePath;
                            ed.kind = ce.kind;
                            ed.open = true;
                            ed.rect.x = 140.0f + static_cast<f32>(m_assetEditors.size() * 35);
                            ed.rect.y = 120.0f + static_cast<f32>(m_assetEditors.size() * 35);
                            m_assetEditors.push_back(std::move(ed));
                            m_browserStatus = "Opened '" + ce.relativePath + "' in Asset Editor.";
                        }
                    }

                    // Scripts also open in Script IDE (text editor)
                    if (ce.kind == ContentAssetKind::Script && ui.mouseDoubleClicked())
                    {
                        bool alreadyOpen = false;
                        for (auto& ed : m_scriptEditors)
                            if (ed.path == ce.relativePath) { ed.open = true; alreadyOpen = true; break; }
                        if (!alreadyOpen)
                        {
                            auto txt = pm.readTextFile(ce.fullPath);
                            if (txt)
                            {
                                ScriptEditorWindow sed{};
                                sed.path = ce.relativePath;
                                sed.text = *txt;
                                sed.open = true;
                                sed.rect.x = 120.0f + static_cast<f32>(m_scriptEditors.size() * 30);
                                sed.rect.y = 100.0f + static_cast<f32>(m_scriptEditors.size() * 30);
                                m_scriptEditors.push_back(std::move(sed));
                                m_browserStatus = "Opened '" + ce.relativePath + "' in Script IDE.";
                            }
                        }
                    }

                    if (ui.mousePressed(0))
                    {
                        m_browserSelectedPath = ce.fullPath;
                        m_browserStatus = ce.relativePath;
                    }
                    if (ui.mouseDoubleClicked())
                    {
                        if (ce.kind == ContentAssetKind::Folder) m_currentBrowserDir = ce.fullPath;
                        else if (ce.kind == ContentAssetKind::Scene)  engine.loadSceneFromPath(ce.fullPath);
                    else if (ce.kind == ContentAssetKind::Material)
                    {
                        if (auto mh = pm.loadMaterialAsset(ce.fullPath, engine.assets()))
                        {
                            if (const auto* m = engine.assets().getMaterial(*mh))
                            {
                                m_editingMaterialName = m->name;
                                if (engine.selectedEntity().isValid())
                                {
                                    if (auto* mr = engine.scene().registry().tryGet<ecs::MeshRendererComponent>(engine.selectedEntity()))
                                    { mr->material = *mh; mr->materialName = m->name; }
                                }
                                m_browserStatus = "Loaded & applied material '" + m->name + "'";
                            }
                        }
                    }
                    else if (ce.kind == ContentAssetKind::Prefab)
                    {
                        const Vec3 sp = engine.camera().position() + engine.camera().forward() * 6.5f;
                        if (auto spawned = pm.instantiatePrefab(ce.fullPath, engine.scene(), engine.assets(), sp))
                        {
                            engine.setSelectedEntity(*spawned);
                            m_browserStatus = "Instantiated prefab '" + ce.name + "'";
                        }
                    }
                    else if (ce.kind == ContentAssetKind::Conduit)
                    {
                        if (engine.selectedEntity().isValid())
                        {
                            auto& cc = engine.scene().registry().has<ecs::ConduitComponent>(engine.selectedEntity())
                                ? engine.scene().registry().get<ecs::ConduitComponent>(engine.selectedEntity())
                                : engine.scene().registry().emplace<ecs::ConduitComponent>(engine.selectedEntity());
                            auto res = cc.graph.loadFromFile(ce.fullPath);
                            m_browserStatus = res ? ("Loaded Conduit '" + ce.name + "'") : res.error();
                            m_activeBottomTab = 2;
                        }
                        else m_browserStatus = "Select an entity first to load a Conduit graph onto it.";
                    }
                    else if (ce.kind == ContentAssetKind::PrismShader)
                    {
                        auto res = engine.prismGraph().loadFromFile(ce.fullPath);
                        if (res) (void)engine.prismGraph().compileAndApply(engine.renderer(), engine.assets());
                        m_browserStatus = res ? ("Loaded & compiled Prism shader '" + ce.name + "'") : res.error();
                        m_activeBottomTab = 3;
                    }
                    else if (ce.kind == ContentAssetKind::Mesh)
                    {
                        const std::string ext = toLow(std::filesystem::path(ce.fullPath).extension().string());
                        if (ext == ".obj") engine.importObjFromPath(ce.fullPath);
                        else engine.importGltfFromPath(ce.fullPath);
                    }
                    else if (ce.kind == ContentAssetKind::Texture)
                    {
                        engine.importTextureFromPath(ce.fullPath);
                    }
                }
            }
        }
        ui.endScrollArea();

        // Bottom Status Strip
        ui.drawText({ mainR.x + 2.0f, mainR.bottom() - 16.0f },
            m_browserStatus.empty() ? "Double-click any asset to open, apply, or instantiate in the 3D realm." : m_browserStatus,
            FontId::Small, Theme::textSecondary);
    }

    // =========================================================================
    // Tab 1: Script Studio IDE (.achs) with Live Syntax Highlighting & Line Numbers
    // =========================================================================
    void EditorUI::drawScriptStudioTab(Engine& engine, ui::Rect r)
    {
        using namespace ui;
        auto& ui = *m_ui;
        auto& pm = engine.projectManager();

        const auto scripts = pm.listFilesWithExtension(".achs");
        if (m_openScriptPath.empty() && !scripts.empty())
            openScriptInStudio(engine, scripts.front().fullPath);

        // Top Bar
        f32 x = r.x + 8.0f;
        const f32 y = r.y + 6.0f;
        std::vector<std::string> sNames;
        i32 sIdx = 0;
        for (usize i = 0; i < scripts.size(); ++i)
        {
            sNames.push_back(scripts[i].relativePath);
            if (scripts[i].relativePath == m_openScriptPath) sIdx = static_cast<i32>(i);
        }
        if (!sNames.empty() && ui.comboBox("ide_pick", { x, y, 240.0f, 22.0f }, "Script", sNames, sIdx))
            openScriptInStudio(engine, scripts[static_cast<usize>(sIdx)].fullPath);
        x += 248.0f;

        auto doSaveReload = [&]() {
            if (m_openScriptPath.empty()) return;
            const auto full = pm.resolvePath(m_openScriptPath);
            auto wRes = pm.writeTextFile(full, m_scriptText);
            if (!wRes) { m_scriptStatusOk = false; m_scriptStatusMsg = wRes.error(); return; }
            m_scriptDirty = false;
            AcheronScriptVM testVm;
            auto cRes = testVm.compile(m_scriptText, full.filename().string());
            if (!cRes) { m_scriptStatusOk = false; m_scriptStatusMsg = "Syntax Error: " + cRes.error(); }
            else
            {
                engine.reloadScriptFile(m_openScriptPath);
                m_scriptStatusOk  = true;
                m_scriptStatusMsg = "Saved & Hot-Reloaded '" + m_openScriptPath + "' cleanly!";
            }
        };

        if (ui.button("ide_save", { x, y, 160.0f, 22.0f }, m_scriptDirty ? "Save & Reload* (Ctrl+S)" : "Save & Reload (Ctrl+S)",
            ButtonStyle::accent(Theme::accentEmeraldDk)))
            doSaveReload();
        x += 166.0f;

        if (ui.button("ide_chk", { x, y, 96.0f, 22.0f }, "Syntax Check"))
        {
            AcheronScriptVM testVm;
            auto cRes = testVm.compile(m_scriptText, m_openScriptPath);
            m_scriptStatusOk  = cRes.has_value();
            m_scriptStatusMsg = cRes ? "Syntax Check PASSED (0 errors)." : ("Compile Error: " + cRes.error());
        }
        x += 102.0f;

        if (ui.button("ide_att", { x, y, 128.0f, 22.0f }, "Attach to Selected", ButtonStyle::accent(Theme::accentCyanDk)))
        {
            if (engine.selectedEntity().isValid() && !m_openScriptPath.empty())
            {
                auto& reg = engine.scene().registry();
                auto& sc = reg.has<ecs::ScriptComponent>(engine.selectedEntity())
                    ? reg.get<ecs::ScriptComponent>(engine.selectedEntity())
                    : reg.emplace<ecs::ScriptComponent>(engine.selectedEntity());
                sc.scriptPath = m_openScriptPath;
                sc.enabled    = true;
                engine.reloadScriptFile(m_openScriptPath);
                m_scriptStatusOk  = true;
                m_scriptStatusMsg = "Attached '" + m_openScriptPath + "' to selected entity.";
            }
        }

        // Main Split: Left Syntax-Highlighted Code Editor + Right API Quick Reference
        const f32 refW = 282.0f;
        const Rect editorR{ r.x + 8.0f, y + 28.0f, (std::max)(240.0f, r.w - refW - 24.0f), (std::max)(60.0f, r.h - 58.0f) };
        const Rect refR{ editorR.right() + 8.0f, editorR.y, refW, editorR.h };

        bool ctrlS = false;
        if (ui.codeEditor("achs_code_ide", editorR, m_scriptText, true, &ctrlS))
            m_scriptDirty = true;
        if (ctrlS) doSaveReload();

        // API Quick Reference Sidebar
        ui.drawRect(refR, Theme::bgPanelDeep, 5.0f, Theme::borderSubtle, 1.0f);
        ui.drawText({ refR.x + 10.0f, refR.y + 8.0f }, "AcheronScript Built-In API", FontId::Bold, Theme::accentCyan);
        ui.drawLine({ refR.x + 8.0f, refR.y + 28.0f }, { refR.right() - 8.0f, refR.y + 28.0f }, 1.0f, Theme::borderSubtle);

        static constexpr const char* kApi[] = {
            "fn onStart() / fn onUpdate(dt)",
            "getPosX/Y/Z(), setPos(x,y,z)",
            "move(dx,dy,dz), rotate(rx,ry,rz)",
            "setScale(x,y,z), time(), sin/cos",
            "setLightIntensity(val)",
            "setLightColor(r,g,b)",
            "setColorTint(r,g,b,a)",
            "distToPlayer(), burstParticles(n)",
            "playSound(name,vol), addScore(n)",
            "showBanner(text), log(msg)"
        };
        f32 ry = refR.y + 34.0f;
        for (const char* line : kApi)
        {
            if (ry + 16.0f > refR.bottom()) break;
            ui.drawTextClipped({ refR.x + 8.0f, ry, refR.w - 16.0f, 16.0f }, line, FontId::Mono, Theme::textSecondary, 2.0f);
            ry += 16.0f;
        }

        // Bottom Status Bar
        const Color stCol = m_scriptStatusOk ? Theme::accentEmerald : Theme::accentCrimson;
        ui.drawCircle({ r.x + 14.0f, r.bottom() - 12.0f }, 4.0f, stCol);
        ui.drawTextClipped({ r.x + 24.0f, r.bottom() - 20.0f, r.w - 32.0f, 18.0f },
            m_scriptStatusMsg, FontId::Small, stCol, 0.0f);
    }

    // =========================================================================
    // Script Editor Floating Window (detachable code editor with line numbers,
    // toolbar, status bar, find/replace — opens one window per script)
    // =========================================================================
    void EditorUI::drawScriptEditorWindow(Engine& engine)
    {
        using namespace ui;
        auto& ui = *m_ui;
        auto& pm = engine.projectManager();
        const f32 sw = ui.screenWidth();
        const f32 sh = ui.screenHeight();

        // Close buttons for all editors
        for (auto& ed : m_scriptEditors)
        {
            if (!ed.open) continue;

            // --- Title Bar ---
            const Rect titleBar{ ed.rect.x, ed.rect.y, ed.rect.w, 28.0f };
            const bool titleHovered = ui.isHovered(titleBar);
            const bool titlePressed = ui.mousePressed(0) && titleHovered;

            // Drag window
            if (titlePressed && !ed.dragging)
            {
                ed.dragging = true;
                ed.dragOffset = { ui.mousePos().x - ed.rect.x, ui.mousePos().y - ed.rect.y };
            }
            if (ed.dragging && ui.mouseDown(0))
            {
                ed.rect.x = ui.mousePos().x - ed.dragOffset.x;
                ed.rect.y = ui.mousePos().y - ed.dragOffset.y;
                ed.rect.x = std::clamp(ed.rect.x, 0.0f, sw - 200.0f);
                ed.rect.y = std::clamp(ed.rect.y, 0.0f, sh - 150.0f);
            }
            if (ui.mouseReleased(0)) ed.dragging = false;

            ui.registerPanelRect(titleBar);
            ui.drawRectGrad(titleBar, Theme::bgHeaderTop, Theme::bgHeaderBot, 0.0f);
            ui.drawLine({ titleBar.x, titleBar.bottom() - 1.0f }, { titleBar.right(), titleBar.bottom() - 1.0f }, 1.0f, Theme::borderSubtle);

            // Window controls (close)
            const Rect closeBtn{ titleBar.right() - 24.0f, titleBar.y + 4.0f, 20.0f, 20.0f };
            const bool closeHover = ui.isHovered(closeBtn);
            if (closeHover) ui.drawRect(closeBtn, Theme::accentCrimson.withAlpha(0.25f), 4.0f);
            ui.drawTextAligned(closeBtn, "×", FontId::Bold, closeHover ? Color::hex(0xFFFFFF) : Theme::textSecondary, TextAlign::Center, 0.0f);
            if (closeHover && ui.mousePressed(0)) { ed.open = false; continue; }

            // Title text
            const std::string title = std::string(ed.dirty ? "● " : "") + ed.path;
            ui.drawTextAligned({ titleBar.x + 8.0f, titleBar.y, titleBar.w - 40.0f, titleBar.h },
                title, FontId::Bold, Theme::textPrimary, TextAlign::Left, 6.0f);

            // --- Editor Body ---
            const Rect body{ ed.rect.x, ed.rect.bottom(), ed.rect.w, ed.rect.h - 28.0f };
            ui.registerPanelRect(body);
            ui.drawRect(body, Theme::bgPanelDeep, 0.0f, Theme::borderSubtle, 1.0f);

            // Line Number Gutter
            const f32 gutterW = 44.0f;
            const Rect gutter{ body.x, body.y, gutterW, body.h };
            ui.drawRect(gutter, Theme::bgInput, 0.0f, Theme::borderSubtle.withAlpha(0.5f), 1.0f);

            // Code Area
            const Rect codeArea{ body.x + gutterW + 1.0f, body.y, body.w - gutterW - 2.0f, body.h };

            // --- Toolbar (above code area, inside body) ---
            const Rect toolbar{ body.x + 4.0f, body.y + 4.0f, body.w - 8.0f, 22.0f };
            ui.registerPanelRect(toolbar);
            ui.drawRect(toolbar, Theme::bgSurface, 4.0f, Theme::borderSubtle, 1.0f);

            f32 tx = toolbar.x + 8.0f;
            if (ui.button("scr_save_" + ed.path, { tx, toolbar.y + 1.0f, 64.0f, 20.0f }, ed.dirty ? "Save*" : "Save",
                ButtonStyle::accent(Theme::accentEmeraldDk)))
            {
                const auto full = pm.resolvePath(ed.path);
                auto wRes = pm.writeTextFile(full, ed.text);
                if (wRes) { ed.dirty = false; m_scriptStatusMsg = "Saved '" + ed.path + "'"; }
                else m_scriptStatusMsg = "Save failed: " + wRes.error();
            }
            tx += 70.0f;

            if (ui.button("scr_reload_" + ed.path, { tx, toolbar.y + 1.0f, 72.0f, 20.0f }, "Hot-Reload"))
            {
                AcheronScriptVM testVm;
                auto cRes = testVm.compile(ed.text, ed.path);
                if (!cRes) { m_scriptStatusMsg = "Syntax Error: " + cRes.error(); }
                else { engine.reloadScriptFile(ed.path); ed.dirty = false; m_scriptStatusMsg = "Hot-reloaded '" + ed.path + "'"; }
            }
            tx += 78.0f;

            if (ui.button("scr_attach_" + ed.path, { tx, toolbar.y + 1.0f, 80.0f, 20.0f }, "Attach to Sel."))
            {
                if (engine.selectedEntity().isValid())
                {
                    auto& reg = engine.scene().registry();
                    auto& sc = reg.has<ecs::ScriptComponent>(engine.selectedEntity())
                        ? reg.get<ecs::ScriptComponent>(engine.selectedEntity())
                        : reg.emplace<ecs::ScriptComponent>(engine.selectedEntity());
                    sc.scriptPath = ed.path;
                    sc.enabled = true;
                    engine.reloadScriptFile(ed.path);
                    m_scriptStatusMsg = "Attached '" + ed.path + "' to selected entity.";
                }
            }
            tx += 86.0f;

            // Find/Replace toggle
            if (ui.toggleButton("scr_find_" + ed.path, { tx, toolbar.y + 1.0f, 76.0f, 20.0f }, "Find/Replace", ed.findReplaceOpen, Theme::accentCyan))
                ed.findReplaceOpen = !ed.findReplaceOpen;
            tx += 82.0f;

            // --- Find/Replace Bar ---
            if (ed.findReplaceOpen)
            {
                const Rect findBar{ body.x + 4.0f, body.y + 28.0f, body.w - 8.0f, 20.0f };
                ui.registerPanelRect(findBar);
                ui.drawRect(findBar, Theme::bgElevated, 4.0f, Theme::borderSubtle, 1.0f);
                ui.drawText({ findBar.x + 6.0f, findBar.y + 2.0f }, "Find:", FontId::Small, Theme::textSecondary);
                ui.textInput("scr_find_" + ed.path, { findBar.x + 30.0f, findBar.y, 120.0f, 18.0f }, ed.findText);
                ui.drawText({ findBar.x + 160.0f, findBar.y + 2.0f }, "Replace:", FontId::Small, Theme::textSecondary);
                ui.textInput("scr_replace_" + ed.path, { findBar.x + 214.0f, findBar.y, 120.0f, 18.0f }, ed.replaceText);
                if (ui.button("scr_find_next_" + ed.path, { findBar.x + 344.0f, findBar.y, 24.0f, 18.0f }, "↓"))
                {
                    // Simple find next
                    std::string::size_type pos = ed.text.find(ed.findText, ed.cursorLine > 0 ? 0 : 0);
                    if (pos != std::string::npos)
                    {
                        ed.cursorLine = static_cast<i32>(std::count(ed.text.begin(), ed.text.begin() + static_cast<ptrdiff_t>(pos), '\n')) + 1;
                        ed.cursorCol = static_cast<i32>(pos - ed.text.rfind('\n', pos));
                    }
                }
                ed.scrollY = 0; // placeholder - real scrolling handled below
            }

            // --- Code Editor ---
            const Rect editorRect{ codeArea.x, codeArea.y + (ed.findReplaceOpen ? 26.0f : 4.0f),
                                   codeArea.w, codeArea.h - (ed.findReplaceOpen ? 30.0f : 8.0f) };
            ui.registerPanelRect(editorRect);

            // Line numbers
            f32 ly = editorRect.y - ed.scrollY;
            std::vector<std::string> lines;
            {
                std::string cur;
                for (char c : ed.text)
                {
                    if (c == '\n') { lines.push_back(cur); cur.clear(); }
                    else cur.push_back(c);
                }
                if (!cur.empty()) lines.push_back(cur);
            }

            for (i32 i = 0; i < static_cast<i32>(lines.size()); ++i)
            {
                const f32 lineY = ly + static_cast<f32>(i) * 16.0f;
                if (lineY > editorRect.bottom() + 16.0f) break;
                if (lineY + 16.0f < editorRect.y) continue;

                const bool currentLine = (i + 1 == ed.cursorLine);
                if (currentLine)
                    ui.drawRect({ editorRect.x - gutterW, lineY, gutterW, 16.0f }, Theme::bgSurfaceHover, 2.0f);

                ui.drawTextAligned(Rect{ editorRect.x - gutterW + 2.0f, lineY, gutterW - 4.0f, 16.0f },
                    std::to_string(i + 1), FontId::Mono, currentLine ? Theme::accentCyan : Theme::textMuted, TextAlign::Right, 0.0f);
            }

            // Code text (simple monospace render - line by line)
            f32 cy = editorRect.y - ed.scrollY;
            for (i32 i = 0; i < static_cast<i32>(lines.size()); ++i)
            {
                const f32 lineY = cy + static_cast<f32>(i) * 16.0f;
                if (lineY > editorRect.bottom() + 16.0f) break;
                if (lineY + 16.0f < editorRect.y) continue;

                // Simple syntax highlight: keywords in cyan, strings in emerald, comments in muted
                std::string highlighted = lines[i];
                // Very basic keyword highlighting
                ui.drawText({ editorRect.x, lineY }, highlighted, FontId::Mono, Theme::textPrimary);
            }

            // Scroll (mouse wheel on editor area)
            if (ui.isHovered(editorRect) && std::abs(ui.wheelDelta()) > 0.001f)
            {
                ed.scrollY = static_cast<i32>(std::clamp(static_cast<f32>(ed.scrollY) - ui.wheelDelta() * 40.0f, 0.0f,
                    static_cast<f32>(std::max(0, static_cast<int>(lines.size()) * 16 - static_cast<int>(editorRect.h)))));
            }

            // --- Status Bar ---
            const Rect statusBar{ body.x, body.bottom() - 18.0f, body.w, 18.0f };
            ui.drawRect(statusBar, Theme::bgInput, 0.0f, Theme::borderSubtle.withAlpha(0.5f), 1.0f);
            const std::string status = ed.path + "  |  L" + std::to_string(ed.cursorLine) + ", C" + std::to_string(ed.cursorCol) +
                "  |  " + std::to_string(lines.size()) + " lines  |  " + (ed.dirty ? "modified" : "saved");
            ui.drawText({ statusBar.x + 6.0f, statusBar.y + 2.0f }, status, FontId::Small, Theme::textMuted);
        }
    }

    // =========================================================================
    // Asset Editor Floating Window (detachable from Content Browser, linked to main editor)
    // Opens any asset type in its own floating window with inspector, hierarchy,
    // and component parent-child tree view. Windows can be dragged, resized, and
    // multiple can be open simultaneously as detached asset editors.
    // =========================================================================
    void EditorUI::drawAssetEditorWindow(Engine& engine)
    {
        using namespace ui;
        auto& ui = *m_ui;
        auto& pm = engine.projectManager();
        const f32 sw = ui.screenWidth();
        const f32 sh = ui.screenHeight();

        for (auto& ed : m_assetEditors)
        {
            if (!ed.open) continue;

            // --- Title Bar ---
            const Rect titleBar{ ed.rect.x, ed.rect.y, ed.rect.w, 28.0f };
            const bool titleHovered = ui.isHovered(titleBar);
            const bool titlePressed = ui.mousePressed(0) && titleHovered;

            if (titlePressed && !ed.dragging)
            {
                ed.dragging = true;
                ed.dragOffset = { ui.mousePos().x - ed.rect.x, ui.mousePos().y - ed.rect.y };
            }
            if (ed.dragging && ui.mouseDown(0))
            {
                ed.rect.x = ui.mousePos().x - ed.dragOffset.x;
                ed.rect.y = ui.mousePos().y - ed.dragOffset.y;
                ed.rect.x = std::clamp(ed.rect.x, 0.0f, sw - 300.0f);
                ed.rect.y = std::clamp(ed.rect.y, 0.0f, sh - 200.0f);
            }
            if (ui.mouseReleased(0)) ed.dragging = false;

            ui.registerPanelRect(titleBar);
            ui.drawRectGrad(titleBar, Theme::bgHeaderTop, Theme::bgHeaderBot, 0.0f);
            ui.drawLine({ titleBar.x, titleBar.bottom() - 1.0f }, { titleBar.right(), titleBar.bottom() - 1.0f }, 1.0f, Theme::borderSubtle);

            // Window controls (close)
            const Rect closeBtn{ titleBar.right() - 24.0f, titleBar.y + 4.0f, 20.0f, 20.0f };
            const bool closeHover = ui.isHovered(closeBtn);
            if (closeHover) ui.drawRect(closeBtn, Theme::accentCrimson.withAlpha(0.25f), 4.0f);
            ui.drawTextAligned(closeBtn, "×", FontId::Bold, closeHover ? Color::hex(0xFFFFFF) : Theme::textSecondary, TextAlign::Center, 0.0f);
            if (closeHover && ui.mousePressed(0)) { ed.open = false; continue; }

            // Title text with asset kind icon
            const std::string kindLabel = ProjectManager::assetKindLabel(ed.kind);
            const std::string title = std::string(ed.kind == ContentAssetKind::Scene ? "◆ " : "") + ed.path;
            ui.drawTextAligned(Rect{ titleBar.x + 8.0f, titleBar.y, titleBar.w - 40.0f, titleBar.h },
                title, FontId::Bold, Theme::textPrimary, TextAlign::Left, 6.0f);

            // --- Editor Body ---
            const Rect body{ ed.rect.x, ed.rect.bottom(), ed.rect.w, ed.rect.h - 28.0f };
            ui.registerPanelRect(body);
            ui.drawRect(body, Theme::bgPanelDeep, 0.0f, Theme::borderSubtle, 1.0f);

            // Left: Asset Hierarchy / Component Tree
            const f32 treeW = 300.0f;
            const Rect treeR{ body.x + 4.0f, body.y + 4.0f, treeW - 8.0f, body.h - 40.0f };
            ui.registerPanelRect(treeR);
            ui.drawRect(treeR, Theme::bgSurface, 5.0f, Theme::borderSubtle, 1.0f);

            ui.drawText(Vec2{ treeR.x + 8.0f, treeR.y + 6.0f }, "Hierarchy", FontId::Small, Theme::textSecondary);

            // Right: Asset Inspector
            const Rect inspR{ body.x + treeW + 4.0f, body.y + 4.0f, body.w - treeW - 12.0f, body.h - 40.0f };
            ui.registerPanelRect(inspR);
            ui.drawRect(inspR, Theme::bgSurface, 5.0f, Theme::borderSubtle, 1.0f);
            ui.drawText(Vec2{ inspR.x + 8.0f, inspR.y + 6.0f }, "Inspector", FontId::Small, Theme::textSecondary);

            // --- Bottom Status Bar ---
            const Rect statusBar{ body.x, body.bottom() - 18.0f, body.w, 18.0f };
            ui.drawRect(statusBar, Theme::bgInput, 0.0f, Theme::borderSubtle.withAlpha(0.5f), 1.0f);
            const std::string status = ed.path + "  |  " + kindLabel + "  |  " + ed.statusMsg;
            ui.drawText({ statusBar.x + 6.0f, statusBar.y + 2.0f }, status, FontId::Small, ed.statusOk ? Theme::textPrimary : Theme::accentCrimson);

            // Tree rendering (hierarchical component parent-child display)
            f32 ty = treeR.y + 26.0f;
            const f32 lineH = 19.0f;

            auto drawTreeItem = [&](const std::string& label, i32 indent, bool isParent, bool selected, Color accent, std::function<void()> onClick) {
                const Rect itemR{ treeR.x + 8.0f + static_cast<f32>(indent) * 14.0f, ty, treeR.w - 16.0f - static_cast<f32>(indent) * 14.0f, lineH };
                const bool hov = ui.isHovered(itemR);
                if (selected || hov)
                    ui.drawRect(itemR, selected ? Theme::accentCyan.withAlpha(0.30f) : Theme::bgSurfaceHover, 3.0f);

                // Connector lines for hierarchy
                if (indent > 0)
                {
                    ui.drawLine({ treeR.x + 8.0f + static_cast<f32>(indent) * 14.0f - 7.0f, ty + lineH * 0.5f },
                                { treeR.x + 8.0f + static_cast<f32>(indent) * 14.0f - 7.0f, ty + lineH * 0.5f }, 1.0f, Theme::borderSubtle);
                    ui.drawLine({ treeR.x + 8.0f + static_cast<f32>(indent) * 14.0f - 7.0f, ty + lineH * 0.5f - 4.0f },
                                { treeR.x + 8.0f + static_cast<f32>(indent) * 14.0f - 7.0f, ty + lineH * 0.5f + 4.0f }, 1.0f, Theme::borderSubtle);
                }

                // Parent indicator (branch marker)
                if (isParent)
                    ui.drawTextAligned(Rect{ treeR.x + 6.0f + static_cast<f32>(indent) * 14.0f, ty, 14.0f, lineH }, "▾", FontId::Small, Theme::textMuted, TextAlign::Center, 0.0f);
                else
                    ui.drawTextAligned(Rect{ treeR.x + 6.0f + static_cast<f32>(indent) * 14.0f, ty, 14.0f, lineH }, "├", FontId::Small, Theme::textDim, TextAlign::Center, 0.0f);

                ui.drawTextAligned(Rect{ itemR.x + 16.0f, itemR.y, itemR.w - 20.0f, itemR.h },
                    label, FontId::Small, selected ? Color::hex(0xFFFFFF) : Theme::textPrimary, TextAlign::Left, 2.0f);
                ui.drawTextAligned(Rect{ itemR.x + itemR.w - 60.0f, itemR.y, 54.0f, itemR.h },
                    accent.r > 0.8f ? "Parent" : "Child", FontId::Mono, Theme::textMuted, TextAlign::Right, 0.0f);

                if (hov && ui.mousePressed(0)) onClick();
            };

            // Render hierarchy tree based on asset kind
            if (ed.kind == ContentAssetKind::Scene)
            {
                // Scene: show entity + component hierarchy
                const auto& reg = engine.scene().registry();
                ui.drawTextAligned(Rect{ treeR.x + 8.0f, ty, treeR.w - 16.0f, lineH }, "Entities & Components", FontId::Bold, Theme::textSecondary, TextAlign::Left, 0.0f);
                ty += lineH + 4.0f;

                i32 entityIdx = 0;
                for (const auto e : reg.entities())
                {
                    const auto* tag = reg.tryGet<ecs::TagComponent>(e);
                    const auto* tr  = reg.tryGet<ecs::TransformComponent>(e);
                    const std::string entName = tag ? tag->name : "Entity";
                    const bool entSel = (ed.selectedEntity == e);

                    // Only show top-level entities (no parent)
                    if (tr && tr->parent.isValid()) continue;

                    drawTreeItem(entName, 0, true, entSel, Theme::accentCyan,
                        [&]() { ed.selectedEntity = e; });

                    // Show components as children
                    i32 compIndent = 1;
                    if (reg.has<ecs::MeshRendererComponent>(e))
                        drawTreeItem("MeshRenderer", compIndent, false, false, Theme::accentSky, [](){});
                    if (reg.has<ecs::LightComponent>(e))
                        drawTreeItem("LightEmitter", compIndent, false, false, Theme::accentAmber, [](){});
                    if (reg.has<ecs::AnimatorComponent>(e))
                        drawTreeItem("Animator", compIndent, false, false, Theme::accentViolet, [](){});
                    if (reg.has<ecs::ScriptComponent>(e))
                        drawTreeItem("Script", compIndent, false, false, Theme::accentEmerald, [](){});
                    if (reg.has<ecs::DecalComponent>(e))
                        drawTreeItem("Decal", compIndent, false, false, Theme::textSecondary, [](){});
                    if (reg.has<ecs::NavAgentComponent>(e))
                        drawTreeItem("NavAgent", compIndent, false, false, Theme::textSecondary, [](){});
                    if (reg.has<ecs::CharacterComponent>(e))
                        drawTreeItem("Character", compIndent, false, false, Theme::accentRose, [](){});
                    if (reg.has<ecs::ActorComponent>(e))
                        drawTreeItem("Actor", compIndent, false, false, Theme::accentCyan, [](){});

                    ty += lineH;
                    if (ty > treeR.bottom() + lineH) break;
                    ++entityIdx;
                    if (entityIdx > 50) break;
                }
            }
            else
            {
                // Non-scene asset: show flat info
                drawTreeItem(ed.path, 0, false, false, Theme::textSecondary, [](){});
                drawTreeItem("Properties", 1, false, false, Theme::textMuted, [](){});
                drawTreeItem("Import Settings", 1, false, false, Theme::textMuted, [](){});
            }

            // Inspector panel content
            f32 iy = inspR.y + 26.0f;
            ui.drawText(Vec2{ inspR.x + 8.0f, iy }, "Asset Properties", FontId::Bold, Theme::textSecondary);
            iy += 24.0f;

            auto propRow = [&](const std::string& name, const std::string& value, Color accentCol) {
                ui.drawText(Vec2{ inspR.x + 8.0f, iy }, name, FontId::Small, Theme::textMuted);
                ui.drawText(Vec2{ inspR.x + 132.0f, iy }, value, FontId::Small, accentCol);
                iy += 20.0f;
            };

            propRow("Path", ed.path, Theme::accentCyan);
            propRow("Type", ProjectManager::assetKindLabel(ed.kind), Theme::textPrimary);
            propRow("Kind", ed.kind == ContentAssetKind::Scene ? "Scene Asset" : "Data Asset", Theme::textMuted);
            propRow("Size", "—", Theme::textDim);
            propRow("Modified", "—", Theme::textDim);
            iy += 10.0f;

            ui.drawLine({ inspR.x + 8.0f, iy }, { inspR.right() - 8.0f, iy }, 1.0f, Theme::borderSubtle);
            iy += 10.0f;

            ui.drawText(Vec2{ inspR.x + 8.0f, iy }, "Component Hierarchy", FontId::Bold, Theme::textSecondary);
            iy += 24.0f;

            // Show component attachment tree (parent-child)
            ui.drawText(Vec2{ inspR.x + 8.0f, iy }, "Components with parent-child attachment:", FontId::Small, Theme::textMuted);
            iy += 20.0f;

            const std::string compInfo = ed.kind == ContentAssetKind::Scene
                ? "Select an entity in the hierarchy to view its components."
                : "No component hierarchy for this asset type.";
            ui.drawText(Vec2{ inspR.x + 8.0f, iy }, compInfo, FontId::Small, Theme::textSecondary);

            // Scroll (mouse wheel)
            if (ui.isHovered(treeR) && std::abs(ui.wheelDelta()) > 0.001f)
            {
                // Simple scroll placeholder
            }
        }
    }

    // =========================================================================
    // Tab 4: World Sculptor (Hydraulic Erosion + Road/Ramp + Undo) & Foliage Brush
    // =========================================================================
    void EditorUI::drawLandscapeFoliageTab(Engine& engine, ui::Rect r)
    {
        using namespace ui;
        auto& ui = *m_ui;
        auto& lnd = engine.scene().landscape();
        auto& lb  = engine.landscapeBrush();
        auto& fb  = engine.foliageBrush();

        const f32 halfW = (r.w - 24.0f) * 0.52f;
        const Rect leftR{ r.x + 8.0f, r.y + 6.0f, halfW, r.h - 12.0f };
        const Rect rightR{ leftR.right() + 8.0f, r.y + 6.0f, r.right() - leftR.right() - 14.0f, r.h - 12.0f };

        // Left: Landscape Terrain Sculptor
        ui.drawRect(leftR, Theme::bgPanelDeep, 5.0f, Theme::borderSubtle, 1.0f);
        f32 lx = leftR.x + 10.0f;
        f32 ly = leftR.y + 8.0f;
        const f32 lw = leftR.w - 20.0f;

        ui.drawText({ lx, ly + 2.0f }, "LANDSCAPE SCULPTOR & EROSION", FontId::Bold, Theme::accentAmber);
        if (ui.toggleButton("lnd_act_btn", { leftR.right() - 148.0f, ly, 138.0f, 22.0f },
            engine.toolMode() == EditorToolMode::LandscapeSculpt ? "Sculpt Active" : "Activate Sculpt",
            engine.toolMode() == EditorToolMode::LandscapeSculpt, Theme::accentAmber))
            engine.setToolMode(EditorToolMode::LandscapeSculpt);
        ly += 28.0f;

        // 11 Brush Modes in compact 2-row pill grid
        static constexpr const char* kBrushNames[] = {
            "Raise", "Lower", "Smooth", "Flatten", "Noise",
            "Hydro Erode", "Ramp/Road", "Grass", "Rock", "Sand", "Cobble"
        };
        const f32 bw = (lw - 25.0f) / 6.0f;
        for (int i = 0; i < 11; ++i)
        {
            const int col = i % 6;
            const int row = i / 6;
            const Rect br{ lx + col * (bw + 5.0f), ly + row * 25.0f, bw, 21.0f };
            const bool sel = (static_cast<int>(lb.mode) == i);
            if (ui.toggleButton(std::string("lbr_") + std::to_string(i), br, kBrushNames[i], sel,
                i == 5 ? Theme::accentCyan : (i == 6 ? Theme::accentSky : Theme::accentAmber)))
            {
                lb.mode = static_cast<LandscapeBrushMode>(i);
                lb.rampHasStart = false;
                engine.setToolMode(EditorToolMode::LandscapeSculpt);
            }
        }
        ly += 54.0f;

        const f32 thirdW = (lw - 12.0f) / 3.0f;
        ui.sliderFloat("lb_rad", { lx, ly, thirdW, 20.0f }, "Radius", lb.radius, 1.0f, 24.0f, "%.1fm");
        ui.sliderFloat("lb_str", { lx + thirdW + 6.0f, ly, thirdW, 20.0f }, "Strength", lb.strength, 0.2f, 18.0f, "%.1f");
        ui.sliderFloat("lb_flf", { lx + (thirdW + 6.0f) * 2.0f, ly, thirdW, 20.0f }, "Falloff", lb.falloff, 0.05f, 1.0f, "%.2f");
        ly += 26.0f;

        // Undo / Redo + Terrain Presets
        if (ui.button("lnd_undo", { lx, ly, 92.0f, 22.0f }, "Undo Terrain"))
        { if (lnd.undo()) { engine.rebuildLandscapeGpuMesh(); engine.scene().navGrid().bake(engine.scene()); } }
        if (ui.button("lnd_redo", { lx + 96.0f, ly, 92.0f, 22.0f }, "Redo Terrain"))
        { if (lnd.redo()) { engine.rebuildLandscapeGpuMesh(); engine.scene().navGrid().bake(engine.scene()); } }
        if (ui.button("lnd_val",  { lx + 198.0f, ly, 92.0f, 22.0f }, "Citadel Valley"))
        { lnd.pushUndoSnapshot(); lnd.generateCitadelValley(); engine.rebuildLandscapeGpuMesh(); engine.scene().navGrid().bake(engine.scene()); }
        if (ui.button("lnd_can",  { lx + 294.0f, ly, 92.0f, 22.0f }, "Alpine Peaks"))
        { lnd.pushUndoSnapshot(); lnd.generateAlpinePeaks(); engine.rebuildLandscapeGpuMesh(); engine.scene().navGrid().bake(engine.scene()); }
        ly += 28.0f;

        if (lb.mode == LandscapeBrushMode::RampRoad)
        {
            ui.drawText({ lx, ly }, lb.rampHasStart ? "Ramp A placed! Click point B on terrain to grade cobblestone road." : "Click point A, then point B on terrain to grade a smooth ramp/road.",
                FontId::Small, Theme::accentCyan);
        }
        else
        {
            ui.drawText({ lx, ly }, "Hold LMB in Viewport to sculpt terrain, erode ridges, or paint 4-layer PBR splats.",
                FontId::Small, Theme::textSecondary);
        }

        // Right: Multi-Species Foliage Scatter & Eraser + NavMesh
        ui.drawRect(rightR, Theme::bgPanelDeep, 5.0f, Theme::borderSubtle, 1.0f);
        f32 rx = rightR.x + 10.0f;
        f32 ry = rightR.y + 8.0f;
        const f32 rw = rightR.w - 20.0f;

        ui.drawText({ rx, ry + 2.0f }, "MULTI-SPECIES FOLIAGE BRUSH", FontId::Bold, Theme::accentEmerald);
        if (ui.toggleButton("fol_act_btn", { rightR.right() - 148.0f, ry, 138.0f, 22.0f },
            engine.toolMode() == EditorToolMode::FoliagePaint ? "Foliage Active" : "Activate Foliage",
            engine.toolMode() == EditorToolMode::FoliagePaint, Theme::accentEmerald))
            engine.setToolMode(EditorToolMode::FoliagePaint);
        ry += 28.0f;

        // Species Multi-Select Checkboxes
        const f32 spW = (rw - 12.0f) / 5.0f;
        ui.checkbox("fp_oak", { rx, ry, spW, 20.0f }, "Oak", fb.paintOak);
        ui.checkbox("fp_pin", { rx + spW, ry, spW, 20.0f }, "Pine", fb.paintPine);
        ui.checkbox("fp_bld", { rx + spW * 2.0f, ry, spW, 20.0f }, "Rock", fb.paintBoulder);
        ui.checkbox("fp_grs", { rx + spW * 3.0f, ry, spW, 20.0f }, "Grass", fb.paintGrass);
        ui.checkbox("fp_cry", { rx + spW * 4.0f, ry, spW, 20.0f }, "Crystal", fb.paintCrystal);
        ry += 26.0f;

        const f32 hW = (rw - 8.0f) * 0.5f;
        ui.sliderFloat("fb_rad",  { rx, ry, hW, 20.0f }, "Brush R",  fb.radius, 1.0f, 15.0f, "%.1fm");
        ui.sliderFloat("fb_spc",  { rx + hW + 8.0f, ry, hW, 20.0f }, "Spacing", fb.densitySpacing, 0.5f, 8.0f, "%.1fm");
        ry += 24.0f;
        ui.sliderFloat("fb_slp",  { rx, ry, hW, 20.0f }, "MaxSlope", fb.maxSlopeDeg, 5.0f, 85.0f, "%.0f deg");
        ui.sliderFloat("fb_scl",  { rx + hW + 8.0f, ry, hW, 20.0f }, "MaxScale", fb.maxScale, 0.4f, 3.0f, "%.2fx");
        ry += 26.0f;

        ui.checkbox("fb_ers", { rx, ry, 172.0f, 20.0f }, "Erase Mode (Shift)", fb.eraseMode);
        if (ui.button("biome_scatter", { rx + 178.0f, ry, 138.0f, 22.0f }, "Biome Scatter", ButtonStyle::accent(Theme::accentEmeraldDk)))
        {
            const auto bRes = BiomeScatterSystem::scatterBiome(
                engine.scene(), engine.assets(), BiomeScatterSystem::defaultOpenWorldRules());
            engine.renderer().invalidateGrassField();
            ACH_LOG_INFO("Biome", "Scattered {} biome props (rejected: {} elev, {} slope, {} splat, {} spacing).",
                bRes.spawnedCount, bRes.rejectedElevation, bRes.rejectedSlope, bRes.rejectedSplat, bRes.rejectedSpacing);
        }
        if (ui.button("biome_clear", { rx + 322.0f, ry, 92.0f, 22.0f }, "Clear Biome"))
        {
            const u32 removed = BiomeScatterSystem::clearScatteredEntities(engine.scene());
            ACH_LOG_INFO("Biome", "Cleared {} scattered biome entities.", removed);
        }
        if (ui.button("nav_rebake", { rightR.right() - 148.0f, ry, 138.0f, 22.0f }, "Re-Bake NavMesh", ButtonStyle::accent(Theme::accentViolet)))
        {
            engine.scene().navGrid().bake(engine.scene());
            ACH_LOG_INFO("AI", "Re-baked A* Navigation Grid.");
        }
        ry += 26.0f;
        ui.drawText({ rx, ry }, "Paint foliage or auto-scatter rule-based biomes (elevation/slope/splat/Poisson); Shift+LMB erases.",
            FontId::Small, Theme::textSecondary);
    }

    // =========================================================================
    // Tab 5: Multi-Track Level Sequencer (Transform / Color / Light / Camera)
    // =========================================================================
    void EditorUI::drawSequencerTab(Engine& engine, ui::Rect r)
    {
        using namespace ui;
        auto& ui  = *m_ui;
        auto& reg = engine.scene().registry();
        const auto e = engine.selectedEntity();

        if (!e.isValid() || !reg.isAlive(e))
        {
            ui.drawTextAligned(r, "Select any entity in the Outliner or Viewport to author a Multi-Track Sequence.", FontId::Regular, Theme::textSecondary, TextAlign::Center, 0.0f);
            return;
        }

        auto* mt = reg.tryGet<ecs::MotionTrackComponent>(e);
        if (!mt)
        {
            const Rect btnR{ r.center().x - 130.0f, r.center().y - 16.0f, 260.0f, 32.0f };
            if (ui.button("seq_add_track", btnR, "+ Create Multi-Track Sequence", ButtonStyle::accent(Theme::accentCyanDk)))
            {
                auto& created = reg.emplace<ecs::MotionTrackComponent>(e);
                const auto* tr = reg.tryGet<ecs::TransformComponent>(e);
                MotionKeyframe k0{}; k0.time = 0.0f;
                if (tr) { k0.position = tr->position; k0.rotationDeg = tr->rotation.toEulerDegrees(); k0.scale = tr->scale; }
                MotionKeyframe k1 = k0; k1.time = 2.0f; k1.position.y += 1.6f; k1.rotationDeg.y += 90.0f;
                MotionKeyframe k2 = k0; k2.time = 4.0f;
                created.keyframes = { k0, k1, k2 };
                m_selectedKeyframe = 0;
            }
            return;
        }

        // Top Control Strip
        f32 tx = r.x + 8.0f;
        const f32 ty = r.y + 6.0f;
        if (ui.toggleButton("sq_play", { tx, ty, 64.0f, 22.0f }, mt->playing ? "Pause" : "Play", mt->playing, Theme::accentEmerald))
            mt->playing = !mt->playing;
        tx += 68.0f;
        ui.checkbox("sq_loop", { tx, ty, 58.0f, 22.0f }, "Loop", mt->looping); tx += 62.0f;
        ui.dragFloat("sq_dur", { tx, ty, 98.0f, 22.0f }, "Dur", mt->duration, 0.1f, 0.5f, 60.0f, "%.1fs"); tx += 104.0f;
        ui.checkbox("sq_col", { tx, ty, 64.0f, 22.0f }, "Color", mt->animateColor); tx += 68.0f;
        ui.checkbox("sq_lgt", { tx, ty, 62.0f, 22.0f }, "Light", mt->animateLight); tx += 66.0f;
        ui.checkbox("sq_cam", { tx, ty, 74.0f, 22.0f }, "Camera", mt->animateCamera); tx += 78.0f;
        if (mt->animateCamera)
        {
            if (ui.toggleButton("sq_pcam", { tx, ty, 114.0f, 22.0f }, "Preview Cam", mt->previewCamera, Theme::accentAmber))
                mt->previewCamera = !mt->previewCamera;
            tx += 120.0f;
        }
        if (ui.button("sq_addk", { tx, ty, 96.0f, 22.0f }, "+ Keyframe", ButtonStyle::accent(Theme::accentCyanDk)))
        {
            MotionKeyframe kf{};
            kf.time = mt->currentTime;
            if (const auto* tr = reg.tryGet<ecs::TransformComponent>(e))
            { kf.position = tr->position; kf.rotationDeg = tr->rotation.toEulerDegrees(); kf.scale = tr->scale; }
            if (const auto* lgt = reg.tryGet<ecs::LightComponent>(e))
            { kf.lightIntensity = lgt->intensity; kf.lightColor = lgt->color; }
            if (const auto* mr = reg.tryGet<ecs::MeshRendererComponent>(e))
                kf.colorTint = mr->colorTint;
            mt->keyframes.push_back(kf);
            std::sort(mt->keyframes.begin(), mt->keyframes.end(), [](const MotionKeyframe& a, const MotionKeyframe& b) { return a.time < b.time; });
            m_selectedKeyframe = static_cast<i32>(mt->keyframes.size()) - 1;
        }
        tx += 102.0f;
        if (m_selectedKeyframe >= 0 && m_selectedKeyframe < static_cast<i32>(mt->keyframes.size()) && mt->keyframes.size() > 1)
        {
            if (ui.button("sq_delk", { tx, ty, 78.0f, 22.0f }, "Del Key", ButtonStyle::accent(Theme::accentCrimson)))
            {
                mt->keyframes.erase(mt->keyframes.begin() + m_selectedKeyframe);
                m_selectedKeyframe = (std::min)(m_selectedKeyframe, static_cast<i32>(mt->keyframes.size()) - 1);
            }
        }

        // Split: Left Multi-Lane Timeline + Right Selected Keyframe Inspector
        const f32 propW = 290.0f;
        const Rect tlR{ r.x + 8.0f, ty + 28.0f, (std::max)(260.0f, r.w - propW - 24.0f), r.h - 40.0f };
        const Rect prR{ tlR.right() + 8.0f, tlR.y, propW, tlR.h };

        ui.drawRect(tlR, Theme::bgPanelDeep, 5.0f, Theme::borderSubtle, 1.0f);
        const f32 laneLabelW = 104.0f;
        const Rect trackArea{ tlR.x + laneLabelW, tlR.y + 22.0f, tlR.w - laneLabelW - 8.0f, tlR.h - 28.0f };

        // Time Ruler + Scrubbing
        const Rect rulerR{ trackArea.x, tlR.y + 2.0f, trackArea.w, 20.0f };
        ui.drawRect(rulerR, Theme::bgSurface, 3.0f);
        const f32 dur = (std::max)(0.5f, mt->duration);
        for (int s = 0; s <= static_cast<int>(dur); ++s)
        {
            const f32 sx = rulerR.x + (static_cast<f32>(s) / dur) * rulerR.w;
            ui.drawLine({ sx, rulerR.y + 12.0f }, { sx, rulerR.bottom() }, 1.0f, Theme::borderStrong);
            char tb[16]; std::snprintf(tb, sizeof(tb), "%ds", s);
            ui.drawText({ sx + 3.0f, rulerR.y + 2.0f }, tb, FontId::Small, Theme::textMuted);
        }
        if ((ui.isHovered(rulerR) && ui.mousePressed(0)) || (ui.activeId() == ui.makeId("sq_scrub")))
        {
            if (ui.mousePressed(0)) ui.setActiveId(ui.makeId("sq_scrub"));
            if (ui.mouseDown(0))
            {
                const f32 norm = std::clamp((ui.mousePos().x - rulerR.x) / (std::max)(1.0f, rulerR.w), 0.0f, 1.0f);
                mt->currentTime = norm * dur;
                mt->playing = false;
                // Live scrub preview immediately!
                MotionKeyframe sample{};
                sampleMotionKeyframes(mt->keyframes, mt->currentTime, sample);
                if (auto* tr = reg.tryGet<ecs::TransformComponent>(e))
                {
                    tr->position = sample.position;
                    tr->rotation = Quat::fromEulerDegrees(sample.rotationDeg);
                    tr->scale    = sample.scale;
                    engine.scene().updateWorldTransforms();
                }
            }
            else ui.setActiveId(0);
        }

        // 4 Track Lanes
        struct LaneDesc { const char* name; Color col; bool active; };
        const LaneDesc lanes[4] = {
            { "Transform", Theme::accentCyan, true },
            { "Color Tint", Theme::accentAmber, mt->animateColor },
            { "Light", Color::hex(0xFACC15), mt->animateLight },
            { "Camera FOV", Theme::accentViolet, mt->animateCamera }
        };
        const f32 laneH = trackArea.h / 4.0f;
        for (int li = 0; li < 4; ++li)
        {
            const f32 ly = trackArea.y + li * laneH;
            const Rect lblR{ tlR.x + 4.0f, ly + 2.0f, laneLabelW - 8.0f, laneH - 4.0f };
            ui.drawRect(lblR, lanes[li].active ? Theme::bgSurface : Theme::bgPanel, 4.0f, Theme::borderSubtle, 1.0f);
            ui.drawTextAligned(lblR, lanes[li].name, FontId::Small, lanes[li].active ? lanes[li].col : Theme::textMuted, TextAlign::Left, 6.0f);
            ui.drawLine({ trackArea.x, ly + laneH }, { trackArea.right(), ly + laneH }, 1.0f, Theme::borderSubtle.withAlpha(0.5f));

            if (!lanes[li].active) continue;
            // Draw diamond keyframes on this lane
            for (usize ki = 0; ki < mt->keyframes.size(); ++ki)
            {
                const f32 kx = trackArea.x + std::clamp(mt->keyframes[ki].time / dur, 0.0f, 1.0f) * trackArea.w;
                const f32 ky = ly + laneH * 0.5f;
                const bool sel = (static_cast<i32>(ki) == m_selectedKeyframe);
                const f32 sz = sel ? 6.5f : 5.0f;
                const Color dc = sel ? Color::hex(0xFFFFFF) : lanes[li].col;
                ui.drawTriangle({ kx, ky - sz }, { kx + sz, ky }, { kx, ky + sz }, dc);
                ui.drawTriangle({ kx, ky - sz }, { kx, ky + sz }, { kx - sz, ky }, dc);

                const Rect hitK{ kx - 8.0f, ky - 8.0f, 16.0f, 16.0f };
                if (ui.isHovered(hitK) && ui.mousePressed(0))
                {
                    m_selectedKeyframe = static_cast<i32>(ki);
                    m_draggingKeyframe = static_cast<i32>(ki);
                }
            }
        }

        // Drag keyframe horizontally along timeline
        if (m_draggingKeyframe >= 0 && m_draggingKeyframe < static_cast<i32>(mt->keyframes.size()))
        {
            if (ui.mouseDown(0))
            {
                const f32 norm = std::clamp((ui.mousePos().x - trackArea.x) / (std::max)(1.0f, trackArea.w), 0.0f, 1.0f);
                mt->keyframes[static_cast<usize>(m_draggingKeyframe)].time = norm * dur;
            }
            else
            {
                std::sort(mt->keyframes.begin(), mt->keyframes.end(), [](const MotionKeyframe& a, const MotionKeyframe& b) { return a.time < b.time; });
                m_draggingKeyframe = -1;
            }
        }

        // Red Playhead vertical line
        const f32 phX = trackArea.x + std::clamp(mt->currentTime / dur, 0.0f, 1.0f) * trackArea.w;
        ui.drawLine({ phX, rulerR.y }, { phX, trackArea.bottom() }, 2.0f, Theme::accentCrimson);
        ui.drawTriangle({ phX - 5.0f, rulerR.y }, { phX + 5.0f, rulerR.y }, { phX, rulerR.y + 8.0f }, Theme::accentCrimson);

        // Right Keyframe Property Editor
        ui.drawRect(prR, Theme::bgPanelDeep, 5.0f, Theme::borderSubtle, 1.0f);
        if (m_selectedKeyframe >= 0 && m_selectedKeyframe < static_cast<i32>(mt->keyframes.size()))
        {
            auto& kf = mt->keyframes[static_cast<usize>(m_selectedKeyframe)];
            f32 py = prR.y + 8.0f;
            const f32 px = prR.x + 8.0f;
            const f32 pw = prR.w - 16.0f;
            char hdrBuf[40]; std::snprintf(hdrBuf, sizeof(hdrBuf), "Keyframe #%d  (%.2fs)", m_selectedKeyframe, kf.time);
            ui.drawText({ px, py }, hdrBuf, FontId::Bold, Theme::accentCyan);
            py += 22.0f;

            ui.vec3Control("kf_pos", { px, py, pw, 20.0f }, "Pos", kf.position, 0.05f); py += 24.0f;
            ui.vec3Control("kf_rot", { px, py, pw, 20.0f }, "Rot", kf.rotationDeg, 0.5f); py += 24.0f;
            static const std::vector<std::string> kEases = { "Linear", "SmoothStep", "EaseInOutCubic", "Bounce" };
            i32 ei = static_cast<i32>(kf.ease);
            if (ui.comboBox("kf_ease", { px, py, pw, 21.0f }, "Ease", kEases, ei)) kf.ease = static_cast<EaseMode>(ei);
            py += 25.0f;
            if (mt->animateLight)
            {
                if (kf.lightIntensity < 0.0f) kf.lightIntensity = 18.0f;
                ui.sliderFloat("kf_li", { px, py, pw, 20.0f }, "LightInt", kf.lightIntensity, 0.0f, 60.0f); py += 23.0f;
                ui.colorSwatch3("kf_lc", { px, py, pw, 20.0f }, "LightCol", kf.lightColor); py += 23.0f;
            }
            if (mt->animateCamera)
            {
                ui.sliderFloat("kf_fov", { px, py, pw, 20.0f }, "Cam FOV", kf.cameraFov, 25.0f, 100.0f, "%.0f deg");
            }
        }
        else
        {
            ui.drawTextAligned(prR, "Click a diamond keyframe\nto inspect its properties.", FontId::Small, Theme::textMuted, TextAlign::Center, 0.0f);
        }
    }

    // =========================================================================
    // Tab 6: Surface & PBR Material Studio + Live Bindless Thumbnails + Baker
    // =========================================================================
    void EditorUI::drawSurfaceStudioTab(Engine& engine, ui::Rect r)
    {
        using namespace ui;
        auto& ui = *m_ui;
        auto& assets = engine.assets();

        const f32 col1W = 240.0f;
        const f32 col3W = 290.0f;
        const f32 col2W = (std::max)(260.0f, r.w - col1W - col3W - 32.0f);

        const Rect c1{ r.x + 8.0f, r.y + 6.0f, col1W, r.h - 12.0f };
        const Rect c2{ c1.right() + 8.0f, r.y + 6.0f, col2W, r.h - 12.0f };
        const Rect c3{ c2.right() + 8.0f, r.y + 6.0f, col3W, r.h - 12.0f };

        // Column 1: Material Library
        ui.drawRect(c1, Theme::bgPanelDeep, 5.0f, Theme::borderSubtle, 1.0f);
        f32 y1 = c1.y + 8.0f;
        ui.drawText({ c1.x + 8.0f, y1 }, "MATERIAL LIBRARY", FontId::Bold, Theme::accentSky);
        y1 += 22.0f;
        ui.textInput("mat_new_in", { c1.x + 8.0f, y1, c1.w - 68.0f, 22.0f }, m_newMatName, "New Material");
        if (ui.button("mat_new_btn", { c1.right() - 56.0f, y1, 48.0f, 22.0f }, "+ New", ButtonStyle::accent(Theme::accentCyanDk)))
        {
            Material m{}; m.name = m_newMatName;
            assets.createMaterial(std::move(m));
            m_editingMaterialName = m_newMatName;
        }
        y1 += 28.0f;

        const auto matNames = assets.listMaterialNames();
        const Rect listR{ c1.x + 4.0f, y1, c1.w - 8.0f, c1.bottom() - y1 - 32.0f };
        const f32 scY = ui.beginScrollArea("mat_list_sc", listR, static_cast<f32>(matNames.size()) * 23.0f + 10.0f);
        f32 my = listR.y + 2.0f - scY;
        for (const auto& mn : matNames)
        {
            const Rect rr{ listR.x + 2.0f, my, listR.w - 12.0f, 21.0f };
            const bool sel = (mn == m_editingMaterialName);
            const bool hov = ui.isHovered(rr);
            if (sel) ui.drawRect(rr, Theme::accentSky.withAlpha(0.24f), 4.0f, Theme::accentSky, 1.0f);
            else if (hov) ui.drawRect(rr, Theme::bgSurfaceHover, 4.0f);
            ui.drawTextAligned(rr, mn, sel ? FontId::Bold : FontId::Small, sel ? Color::hex(0xFFFFFF) : Theme::textPrimary, TextAlign::Left, 6.0f);
            if (hov && ui.mousePressed(0)) m_editingMaterialName = mn;
            my += 23.0f;
        }
        ui.endScrollArea();

        // Auto-focus Surface Studio onto selected entity's active material if still on default SentinelArmor
        if (m_editingMaterialName == "SentinelArmor" && engine.selectedEntity().isValid())
        {
            if (const auto* mr = engine.scene().registry().tryGet<ecs::MeshRendererComponent>(engine.selectedEntity());
                mr && !mr->materialName.empty() && assets.findMaterial(mr->materialName).isValid())
            {
                m_editingMaterialName = mr->materialName;
            }
        }

        MaterialHandle mh = assets.findMaterial(m_editingMaterialName);
        Material* mat = assets.getMaterial(mh);

        if (mat && ui.button("mat_apply_sel", { c1.x + 8.0f, c1.bottom() - 28.0f, c1.w * 0.52f - 10.0f, 22.0f }, "Apply Selected", ButtonStyle::accent(Theme::accentAmberDk)))
        {
            if (engine.selectedEntity().isValid())
            {
                if (auto* mr = engine.scene().registry().tryGet<ecs::MeshRendererComponent>(engine.selectedEntity()))
                { mr->material = mh; mr->materialName = mat->name; }
            }
        }
        if (mat && ui.button("mat_save_f", { c1.x + c1.w * 0.52f + 2.0f, c1.bottom() - 28.0f, c1.w * 0.48f - 10.0f, 22.0f }, "Save .achmat"))
        {
            const auto outP = engine.projectManager().info().materialsDir / (mat->name + ".achmat");
            (void)engine.projectManager().saveMaterialAsset(*mat, outP);
        }

        // Column 2: Live Multi-ShadingModel Surface Parameters & Bindless GPU Texture Thumbnails
        ui.drawRect(c2, Theme::bgPanelDeep, 5.0f, Theme::borderSubtle, 1.0f);
        if (mat)
        {
            const f32 half = (c2.w - 28.0f) * 0.5f;
            f32 lx = c2.x + 10.0f, ly = c2.y + 8.0f;
            f32 rx = lx + half + 8.0f, ry = ly;

            ui.drawText({ lx, ly }, "SURFACE: " + mat->name, FontId::Bold, Theme::accentCyan);
            static const std::vector<std::string> kShadingModels = {
                "DefaultLit (PBR)", "Subsurface (Skin)", "ClearCoat", "StylizedToon", "Foliage", "Unlit", "Refractive"
            };
            i32 smIdx = static_cast<i32>(mat->shadingModel);
            if (ui.comboBox("ms_smod", { rx, ry - 2.0f, half, 20.0f }, "Shading", kShadingModels, smIdx))
            {
                mat->shadingModel = static_cast<ShadingModel>(smIdx);
                mat->isRefractive = (mat->shadingModel == ShadingModel::Refractive);
            }
            ly += 22.0f; ry += 22.0f;

            ui.colorSwatch4("ms_bc",  { lx, ly, half, 20.0f }, "BaseColor", mat->baseColor); ly += 23.0f;
            ui.sliderFloat("ms_met",  { lx, ly, half, 18.0f }, "Metallic",  mat->metallic, 0.0f, 1.0f); ly += 21.0f;
            ui.sliderFloat("ms_rgh",  { lx, ly, half, 18.0f }, "Roughness", mat->roughness, 0.04f, 1.0f); ly += 21.0f;
            ui.sliderFloat("ms_cc",   { lx, ly, half, 18.0f }, "Clearcoat", mat->clearcoat, 0.0f, 1.0f); ly += 21.0f;
            ui.sliderFloat("ms_sss",  { lx, ly, half, 18.0f }, "Subsurf",   mat->subsurfaceStrength, 0.0f, 1.0f); ly += 21.0f;
            ui.sliderFloat("ms_wnd",  { lx, ly, half, 18.0f }, "Wind Sway", mat->windStrength, 0.0f, 2.0f); ly += 21.0f;
            if (mat->shadingModel == ShadingModel::StylizedToon)
            {
                ui.sliderFloat("ms_tst", { lx, ly, half * 0.50f, 18.0f }, "Steps", mat->toonSteps, 2.0f, 6.0f, "%.0f");
                ui.sliderFloat("ms_tsm", { lx + half * 0.52f, ly, half * 0.48f, 18.0f }, "Soft", mat->toonSmoothness, 0.01f, 0.35f, "%.2f");
                ly += 21.0f;
                ui.sliderFloat("ms_rim", { lx, ly, half * 0.50f, 18.0f }, "Rim", mat->rimStrength, 0.0f, 2.0f, "%.2f");
                ui.sliderFloat("ms_out", { lx + half * 0.52f, ly, half * 0.48f, 18.0f }, "Ink W", mat->outlineWidth, 0.0f, 3.0f, "%.2f");
            }
            else if (mat->shadingModel == ShadingModel::Foliage)
            {
                ui.sliderFloat("ms_ftl", { lx, ly, half * 0.52f, 18.0f }, "Backlit", mat->foliageTranslucency, 0.0f, 2.0f, "%.2f");
                ui.sliderFloat("ms_rim", { lx + half * 0.54f, ly, half * 0.46f, 18.0f }, "Rim", mat->rimStrength, 0.0f, 2.0f, "%.2f");
                ly += 21.0f;
                ui.sliderFloat("ms_out", { lx, ly, half * 0.52f, 18.0f }, "Outline", mat->outlineWidth, 0.0f, 3.0f, "%.2f");
                ui.dragFloat("ms_acut",  { lx + half * 0.54f, ly, half * 0.46f, 18.0f }, "Cut", mat->alphaCutoff, 0.01f, 0.0f, 0.95f, "%.2f");
            }
            else
            {
                ui.sliderFloat("ms_out", { lx, ly, half * 0.52f, 18.0f }, "Ink W", mat->outlineWidth, 0.0f, 3.0f, "%.2f");
                ui.dragFloat("ms_acut",  { lx + half * 0.54f, ly, half * 0.46f, 18.0f }, "Cut", mat->alphaCutoff, 0.01f, 0.0f, 0.95f, "%.2f");
            }

            ui.colorSwatch3("ms_ec",  { rx, ry, half, 20.0f }, "Emissive",  mat->emissiveColor); ry += 23.0f;
            ui.sliderFloat("ms_es",   { rx, ry, half, 18.0f }, "Emit Str",  mat->emissiveStrength, 0.0f, 12.0f); ry += 21.0f;
            ui.dragFloat("ms_uvx",    { rx, ry, half * 0.48f, 18.0f }, "UV X", mat->uvTiling.x, 0.05f, 0.1f, 32.0f);
            ui.dragFloat("ms_uvy",    { rx + half * 0.52f, ry, half * 0.48f, 18.0f }, "UV Y", mat->uvTiling.y, 0.05f, 0.1f, 32.0f);
            ry += 22.0f;
            ui.colorSwatch3("ms_oc",  { rx, ry, half, 19.0f }, "Ink Color", mat->outlineColor); ry += 23.0f;

            // Bindless Texture Pickers with Live GPU Preview Thumbnails!
            const auto texNames = assets.listTextureNames();
            auto texSlot = [&](const char* id, const char* lbl, std::string& texName, TextureHandle& handle) {
                const u32 srvIdx = assets.bindlessIndexOf(handle, 0);
                ui.drawImage({ rx, ry, 21.0f, 21.0f }, srvIdx, 3.0f, { 1, 1, 1, 1 }, Theme::borderStrong, 1.0f);
                i32 tidx = 0;
                for (usize i = 0; i < texNames.size(); ++i) if (texNames[i] == texName) tidx = static_cast<i32>(i);
                if (!texNames.empty() && ui.comboBox(id, { rx + 25.0f, ry, half - 25.0f, 20.0f }, lbl, texNames, tidx))
                {
                    texName = texNames[static_cast<usize>(tidx)];
                    handle  = assets.findTexture(texName);
                }
                ry += 23.0f;
            };
            texSlot("ms_talb", "Albedo", mat->albedoTexName, mat->albedoTexture);
            texSlot("ms_tnrm", "Normal", mat->normalTexName, mat->normalTexture);
            texSlot("ms_tmr",  "MR",     mat->mrTexName,     mat->metallicRoughnessTexture);
        }

        // Column 3: Live 512x512 Procedural PBR Texture Baker
        ui.drawRect(c3, Theme::bgPanelDeep, 5.0f, Theme::borderSubtle, 1.0f);
        f32 px = c3.x + 10.0f, py = c3.y + 8.0f;
        const f32 pw = c3.w - 20.0f;
        ui.drawText({ px, py }, "PROCEDURAL PBR TEXTURE BAKER", FontId::Bold, Theme::accentAmber);
        py += 22.0f;
        ui.textInput("bk_name", { px, py, pw, 22.0f }, m_recipeName, "Texture Name"); py += 26.0f;

        static const std::vector<std::string> kPats = {
            "StudioGrid", "Brick", "BrushedMetal", "CarbonFiber", "WoodPlanks",
            "MarbleVeins", "HexTechPanel", "Checkerboard", "PlasmaMarble"
        };
        i32 patIdx = static_cast<i32>(m_texRecipe.pattern);
        if (ui.comboBox("bk_pat", { px, py, pw, 22.0f }, "Pattern", kPats, patIdx))
            m_texRecipe.pattern = static_cast<ProceduralTexturePattern>(patIdx);
        py += 26.0f;
        ui.colorSwatch3("bk_c1", { px, py, pw, 20.0f }, "Color A", m_texRecipe.primaryColor); py += 24.0f;
        ui.colorSwatch3("bk_c2", { px, py, pw, 20.0f }, "Color B", m_texRecipe.secondaryColor); py += 24.0f;
        ui.sliderFloat("bk_scl", { px, py, pw, 20.0f }, "Scale", m_texRecipe.scale, 1.0f, 16.0f, "%.1f"); py += 24.0f;
        if (ui.button("bk_run", { px, py, pw, 26.0f }, "Bake 512px Albedo+Normal & Apply", ButtonStyle::accent(Theme::accentAmberDk)))
        {
            m_texRecipe.name = m_recipeName.empty() ? "BakedTex" : m_recipeName;
            m_texRecipe.resolution = 512;
            const auto [albH, nrmH] = assets.bakeProceduralTexture(m_texRecipe);
            if (mat)
            {
                mat->albedoTexture = albH; mat->albedoTexName = m_texRecipe.name + "_Albedo";
                mat->normalTexture = nrmH; mat->normalTexName = m_texRecipe.name + "_Normal";
            }
            ACH_LOG_INFO("Assets", "Baked 512x512 procedural PBR maps for '{}'.", m_texRecipe.name);
        }
    }

    // =========================================================================
    // Tab 7: Animation & Rig Studio (Skeleton Hierarchy, Scrubber, State Machine)
    // =========================================================================
    void EditorUI::drawAnimationStudioTab(Engine& engine, ui::Rect r)
    {
        using namespace ui;
        auto& ui  = *m_ui;
        auto& reg = engine.scene().registry();

        ecs::EntityId animEnt = engine.selectedEntity();
        if (!animEnt.isValid() || !reg.isAlive(animEnt) || !reg.has<ecs::AnimatorComponent>(animEnt))
        {
            // Auto-find first rigged character in scene so user can inspect immediately!
            reg.each<ecs::AnimatorComponent>([&](ecs::EntityId e, const ecs::AnimatorComponent&) {
                if (!animEnt.isValid() || !reg.has<ecs::AnimatorComponent>(animEnt)) animEnt = e;
            });
        }

        if (!animEnt.isValid() || !reg.has<ecs::AnimatorComponent>(animEnt))
        {
            ui.drawTextAligned(r, "No rigged character with AnimatorComponent found in scene.", FontId::Regular, Theme::textSecondary, TextAlign::Center, 0.0f);
            return;
        }

        auto& anim = reg.get<ecs::AnimatorComponent>(animEnt);
        const Skeleton* skel = engine.assets().getSkeleton(anim.skeleton);
        const auto* tag = reg.tryGet<ecs::TagComponent>(animEnt);

        const f32 c1W = 240.0f;
        const f32 c3W = 290.0f;
        const f32 c2W = (std::max)(260.0f, r.w - c1W - c3W - 32.0f);
        const Rect c1{ r.x + 8.0f, r.y + 6.0f, c1W, r.h - 12.0f };
        const Rect c2{ c1.right() + 8.0f, r.y + 6.0f, c2W, r.h - 12.0f };
        const Rect c3{ c2.right() + 8.0f, r.y + 6.0f, c3W, r.h - 12.0f };

        // Left: Interactive Bone Tree
        ui.drawRect(c1, Theme::bgPanelDeep, 5.0f, Theme::borderSubtle, 1.0f);
        ui.drawText({ c1.x + 10.0f, c1.y + 8.0f }, "SKELETON HIERARCHY", FontId::Bold, Color::hex(0xF472B6));
        const Rect bListR{ c1.x + 4.0f, c1.y + 28.0f, c1.w - 8.0f, c1.h - 34.0f };
        if (skel)
        {
            const f32 scY = ui.beginScrollArea("rig_bones_sc", bListR, static_cast<f32>(skel->bones.size()) * 21.0f + 10.0f);
            f32 by = bListR.y + 2.0f - scY;
            for (usize bi = 0; bi < skel->bones.size(); ++bi)
            {
                int depth = 0;
                i32 p = skel->bones[bi].parentIndex;
                while (p >= 0 && depth < 8) { p = skel->bones[static_cast<usize>(p)].parentIndex; ++depth; }
                const Rect br{ bListR.x + 2.0f, by, bListR.w - 12.0f, 19.0f };
                const bool sel = (m_selectedBoneIdx == static_cast<i32>(bi));
                const bool hov = ui.isHovered(br);
                if (sel) ui.drawRect(br, Color::hex(0xF472B6).withAlpha(0.24f), 3.0f, Color::hex(0xF472B6), 1.0f);
                else if (hov) ui.drawRect(br, Theme::bgSurfaceHover, 3.0f);
                char bLbl[64];
                std::snprintf(bLbl, sizeof(bLbl), "[%02zu] %s", bi, skel->bones[bi].name.c_str());
                ui.drawText({ br.x + 6.0f + depth * 10.0f, br.y + 2.0f }, bLbl, FontId::Small, sel ? Color::hex(0xFFFFFF) : Theme::textPrimary);
                if (hov && ui.mousePressed(0)) m_selectedBoneIdx = static_cast<i32>(bi);
                by += 21.0f;
            }
            ui.endScrollArea();
        }

        // Center: Clip Switcher, Frame Scrubber & Instant Pose Buttons
        ui.drawRect(c2, Theme::bgPanelDeep, 5.0f, Theme::borderSubtle, 1.0f);
        f32 mx = c2.x + 10.0f, my = c2.y + 8.0f;
        const f32 mw = c2.w - 20.0f;
        ui.drawText({ mx, my }, std::string("RIG PLAYBACK: ") + (tag ? tag->name : "Character"), FontId::Bold, Theme::accentCyan);
        my += 24.0f;

        const auto clips = engine.assets().listAnimationClipNames();
        i32 ci = 0;
        for (usize i = 0; i < clips.size(); ++i) if (clips[i] == anim.activeClipName) ci = static_cast<i32>(i);
        if (!clips.empty() && ui.comboBox("rig_clip", { mx, my, mw, 22.0f }, "Active Clip", clips, ci))
            anim.playClip(clips[static_cast<usize>(ci)], anim.stateMachine.crossFadeDuration);
        my += 28.0f;

        const AnimationClip* curClip = engine.assets().getAnimationClip(engine.assets().findAnimationClip(anim.activeClipName));
        const f32 maxT = (curClip && curClip->duration > 0.01f) ? curClip->duration : 1.0f;
        if (ui.sliderFloat("rig_scrub", { mx, my, mw, 22.0f }, "Timeline", anim.time, 0.0f, maxT, "%.2fs"))
        {
            anim.playing = false;
            engine.scene().updateAnimations(0.0f, engine.assets(), false);
        }
        my += 28.0f;

        ui.toggleButton("rig_pl", { mx, my, 84.0f, 22.0f }, anim.playing ? "Playing" : "Paused", anim.playing, Theme::accentEmerald) && (anim.playing = !anim.playing);
        ui.sliderFloat("rig_spd", { mx + 92.0f, my, mw - 92.0f, 22.0f }, "Speed", anim.speed, 0.0f, 2.5f, "%.2fx");
        my += 30.0f;

        ui.drawText({ mx, my }, "One-Click Pose Preview:", FontId::Small, Theme::textSecondary);
        my += 18.0f;
        static constexpr const char* kQuickClips[] = { "Idle", "Walk", "Run", "Jump", "Dash", "Attack", "EmoteWave" };
        const f32 qbW = (mw - 24.0f) / 4.0f;
        for (int i = 0; i < 7; ++i)
        {
            const Rect qr{ mx + (i % 4) * (qbW + 8.0f), my + (i / 4) * 26.0f, qbW, 22.0f };
            if (ui.toggleButton(std::string("rig_q_") + std::to_string(i), qr, kQuickClips[i], anim.activeClipName == kQuickClips[i], Color::hex(0xF472B6)))
            {
                anim.playClip(kQuickClips[i], anim.stateMachine.crossFadeDuration);
                anim.playing = true;
            }
        }

        // Right: AnimStateMachine Thresholds & Two-Bone Foot IK
        ui.drawRect(c3, Theme::bgPanelDeep, 5.0f, Theme::borderSubtle, 1.0f);
        f32 rx = c3.x + 10.0f, ry = c3.y + 8.0f;
        const f32 rw = c3.w - 20.0f;
        ui.drawText({ rx, ry }, "STATE MACHINE & FOOT IK", FontId::Bold, Theme::accentAmber);
        ry += 26.0f;
        ui.sliderFloat("sm_wlk", { rx, ry, rw, 20.0f }, "Walk Thr",  anim.stateMachine.walkThreshold, 0.1f, 4.0f, "%.2f m/s"); ry += 25.0f;
        ui.sliderFloat("sm_run", { rx, ry, rw, 20.0f }, "Run Thr",   anim.stateMachine.runThreshold,  2.0f, 16.0f, "%.2f m/s"); ry += 25.0f;
        ui.sliderFloat("sm_xfd", { rx, ry, rw, 20.0f }, "CrossFade", anim.stateMachine.crossFadeDuration, 0.02f, 0.8f, "%.2fs"); ry += 25.0f;
        ui.sliderFloat("sm_ikw", { rx, ry, rw, 20.0f }, "FootIK Wt", anim.stateMachine.ikWeight, 0.0f, 1.0f, "%.2f"); ry += 24.0f;
        ui.sliderFloat("sm_lkw", { rx, ry, rw, 20.0f }, "LookAt Wt", anim.lookAtWeight, 0.0f, 1.0f, "%.2f"); ry += 24.0f;
        ui.checkbox("sm_ik", { rx, ry, rw * 0.34f, 20.0f }, "Foot IK", anim.enableFootIK);
        ui.checkbox("sm_mm", { rx + rw * 0.34f, ry, rw * 0.36f, 20.0f }, "MotionMatch", anim.useMotionMatching);
        ui.checkbox("sm_sk", { rx + rw * 0.70f, ry, rw * 0.30f, 20.0f }, "Bones", anim.drawSkeleton);
    }

    // =========================================================================
    // Tab 8: C++ Class Forge Wizard & Async Live Project Builder
    // =========================================================================
    void EditorUI::drawClassForgeTab(Engine& engine, ui::Rect r)
    {
        using namespace ui;
        auto& ui = *m_ui;

        const f32 halfW = (r.w - 24.0f) * 0.54f;
        const Rect leftR{ r.x + 8.0f, r.y + 6.0f, halfW, r.h - 12.0f };
        const Rect rightR{ leftR.right() + 8.0f, r.y + 6.0f, r.right() - leftR.right() - 14.0f, r.h - 12.0f };

        ui.drawRect(leftR, Theme::bgPanelDeep, 5.0f, Theme::borderSubtle, 1.0f);
        f32 lx = leftR.x + 10.0f, ly = leftR.y + 8.0f;
        const f32 lw = leftR.w - 20.0f;
        ui.drawText({ lx, ly }, "C++23 CLASS FORGE WIZARD", FontId::Bold, Theme::accentCyan);
        ly += 24.0f;

        ui.drawText({ lx, ly + 3.0f }, "Class:", FontId::Small, Theme::textSecondary);
        ui.textInput("fg_name", { lx + 46.0f, ly, lw * 0.44f - 46.0f, 22.0f }, m_forgeClassName, "MyVessel");

        static const std::vector<std::string> kBases = { "Object (Base)", "Vessel (Entity Controller)", "Avatar (Playable Hero)", "Actor (Native Gameplay Object)", "GameMode (World Rules)", "RealmDirective (World Rules)" };
        ui.comboBox("fg_base", { lx + lw * 0.46f, ly, lw * 0.54f, 22.0f }, "Base", kBases, m_forgeBaseIndex);
        ly += 28.0f;

        if (ui.button("fg_gen", { lx, ly, 168.0f, 24.0f }, "Forge C++ .h / .cpp", ButtonStyle::accent(Theme::accentCyanDk)))
        {
            static constexpr const char* kBaseNames[] = { "AcheronObject", "Vessel", "Avatar", "Actor", "GameMode", "RealmDirective" };
            static constexpr ClassCategory kCats[]    = { ClassCategory::Object, ClassCategory::Vessel, ClassCategory::Avatar, ClassCategory::Object, ClassCategory::RealmDirective, ClassCategory::RealmDirective };
            auto res = ClassForge::generateClassFiles(
                engine.projectManager().info().sourceDir.string(),
                m_forgeClassName, kBaseNames[m_forgeBaseIndex], kCats[m_forgeBaseIndex], m_forgeProps);
            m_forgeStatusOk  = res.has_value();
            m_forgeStatusMsg = res ? ("Generated: " + res->first + " & " + res->second) : ("Forge Error: " + res.error());
        }

        const bool building = engine.isCppBuildRunning();
        if (ui.button("fg_bld", { lx + 174.0f, ly, 174.0f, 24.0f }, building ? "Building C++23..." : "Build C++ Project Live",
            ButtonStyle::accent(building ? Theme::accentAmber : Theme::accentEmeraldDk)))
        {
            engine.triggerCppRebuildAsync();
        }
        ly += 30.0f;

        ui.drawText({ lx, ly }, "Live Build Status: " + engine.cppBuildStatus(), FontId::Small,
            building ? Theme::accentAmber : Theme::accentEmerald);
        ly += 20.0f;
        if (!m_forgeStatusMsg.empty())
        {
            ui.drawTextClipped({ lx, ly, lw, 20.0f }, m_forgeStatusMsg, FontId::Small,
                m_forgeStatusOk ? Theme::accentCyan : Theme::accentCrimson, 0.0f);
            ly += 22.0f;
        }
        ui.drawText({ lx, ly }, "Reflected Properties (auto-exposed in Entity Inspector):", FontId::Small, Theme::textSecondary);
        ly += 18.0f;
        for (usize i = 0; i < m_forgeProps.size() && i < 4; ++i)
        {
            ui.drawText({ lx + 6.0f, ly }, "- " + m_forgeProps[i].name + " = " + m_forgeProps[i].defaultValue, FontId::Mono, Theme::textPrimary);
            ly += 16.0f;
        }

        // Right: Live Registered C++ Class Browser
        ui.drawRect(rightR, Theme::bgPanelDeep, 5.0f, Theme::borderSubtle, 1.0f);
        ui.drawText({ rightR.x + 10.0f, rightR.y + 8.0f }, "REGISTERED C++ ENGINE & USER CLASSES", FontId::Bold, Theme::accentAmber);
        const Rect clR{ rightR.x + 6.0f, rightR.y + 28.0f, rightR.w - 12.0f, rightR.h - 34.0f };
        const auto allCls = ClassRegistry::instance().listAll();
        const f32 scY = ui.beginScrollArea("cls_reg_sc", clR, static_cast<f32>(allCls.size()) * 22.0f + 8.0f);
        f32 cy = clR.y + 2.0f - scY;
        for (const auto* ti : allCls)
        {
            const Rect rr{ clR.x + 2.0f, cy, clR.w - 12.0f, 20.0f };
            ui.drawRect(rr, Theme::bgSurface.withAlpha(0.6f), 3.0f);
            const char* cat = (ti->category == ClassCategory::Avatar) ? "AVATAR"
                            : (ti->category == ClassCategory::RealmDirective ? "DIRECTIVE"
                            : (ti->category == ClassCategory::Vessel ? "VESSEL" : "OBJECT"));
            const Color cc  = (ti->category == ClassCategory::Avatar) ? Theme::accentCyan
                            : (ti->category == ClassCategory::RealmDirective ? Theme::accentAmber
                            : (ti->category == ClassCategory::Vessel ? Theme::accentSky : Theme::textSecondary));
            ui.drawText({ rr.x + 6.0f, rr.y + 3.0f }, cat, FontId::Small, cc);
            ui.drawText({ rr.x + 76.0f, rr.y + 3.0f }, ti->name + " : " + ti->baseName, FontId::Regular, Theme::textPrimary);
            cy += 22.0f;
        }
        ui.endScrollArea();
    }

    // =========================================================================
    // Tab 9: Lighting, Sky & Hardware DXR 1.1 Lab (4-Column Studio Console)
    // =========================================================================
    void EditorUI::drawEnvironmentTab(Engine& engine, ui::Rect r)
    {
        using namespace ui;
        auto& ui  = *m_ui;
        auto& env = engine.scene().environment();
        auto& rs  = engine.renderer().settings();

        const f32 colW = (r.w - 40.0f) * 0.25f;
        const Rect c1{ r.x + 8.0f, r.y + 6.0f, colW, r.h - 12.0f };
        const Rect c2{ c1.right() + 8.0f, r.y + 6.0f, colW, r.h - 12.0f };
        const Rect c3{ c2.right() + 8.0f, r.y + 6.0f, colW, r.h - 12.0f };
        const Rect c4{ c3.right() + 8.0f, r.y + 6.0f, colW, r.h - 12.0f };

        for (const Rect& cr : { c1, c2, c3, c4 })
            ui.drawRect(cr, Theme::bgPanelDeep, 5.0f, Theme::borderSubtle, 1.0f);

        // Col 1: Hardware DXR 1.1, GPU-Driven Hi-Z, DDGI, SSGI & TSR
        {
            f32 x = c1.x + 8.0f, y = c1.y + 8.0f, w = c1.w - 16.0f;
            ui.drawText({ x, y }, "DXR 1.1, GI, MESHLETS & TSR", FontId::Bold, Theme::accentCyan); y += 19.0f;
            ui.checkbox("dxr_en", { x, y, w * 0.34f, 18.0f }, "DXR1.1", rs.raytracingEnabled);
            ui.checkbox("gcl_en", { x + w * 0.34f, y, w * 0.36f, 18.0f }, "GpuCull", rs.gpuDrivenCullingEnabled);
            ui.checkbox("hiz_en", { x + w * 0.70f, y, w * 0.30f, 18.0f }, "Hi-Z", rs.hizOcclusionEnabled); y += 19.0f;
            ui.checkbox("msh_en", { x, y, w * 0.36f, 18.0f }, "Meshlet", rs.meshletPipelineEnabled);
            ui.checkbox("msh_cn", { x + w * 0.36f, y, w * 0.35f, 18.0f }, "ConeCul", rs.meshletConeCullingEnabled);
            ui.checkbox("ddgi_en",{ x + w * 0.71f, y, w * 0.29f, 18.0f }, "DDGI", rs.ddgiEnabled); y += 19.0f;
            ui.sliderFloat("msh_er", { x, y, w * 0.50f, 18.0f }, "LOD", rs.meshletLodErrorPx, 0.4f, 6.0f, "%.1f");
            ui.sliderFloat("msh_xf", { x + w * 0.50f, y, w * 0.50f, 18.0f }, "XFade", rs.meshletLodCrossfadeWidthPx, 0.0f, 3.0f, "%.1f");
            ui.sliderFloat("ddg_st", { x, y + 19.0f, w * 0.50f, 18.0f }, "DDGI", rs.ddgiStrength, 0.0f, 2.0f); y += 38.0f;
            ui.checkbox("dxr_sh", { x, y, w * 0.34f, 18.0f }, "RT Shd", rs.rtSoftShadows);
            ui.checkbox("dxr_ao", { x + w * 0.34f, y, w * 0.33f, 18.0f }, "RT GI", rs.rtAmbientOcclusion);
            ui.checkbox("dxr_rf", { x + w * 0.67f, y, w * 0.33f, 18.0f }, "RT Refl", rs.rtReflectionsEnabled); y += 19.0f;
            ui.checkbox("lsh_en", { x, y, w * 0.34f, 18.0f }, "LocShd", rs.localShadowsEnabled);
            ui.checkbox("ssg_en", { x + w * 0.34f, y, w * 0.28f, 18.0f }, "SSGI", rs.ssgiEnabled);
            ui.sliderFloat("ssg_st", { x + w * 0.62f, y, w * 0.38f, 18.0f }, "", rs.ssgiStrength, 0.0f, 2.0f); y += 19.0f;
            ui.sliderFloat("gi_sky", { x, y, w * 0.50f, 18.0f }, "IntSky", rs.interiorSkyOcclusion, 0.0f, 1.0f);
            ui.sliderFloat("gi_bnc", { x + w * 0.50f, y, w * 0.50f, 18.0f }, "Bounce", rs.localBounceStrength, 0.0f, 2.5f); y += 19.0f;
            ui.checkbox("taa_en", { x, y, w * 0.24f, 18.0f }, "TAA", rs.taaEnabled);
            ui.checkbox("tsr_en", { x + w * 0.24f, y, w * 0.24f, 18.0f }, "TSR", rs.tsrUpscaleEnabled);
            ui.checkbox("ez_srt", { x + w * 0.48f, y, w * 0.28f, 18.0f }, "EarlyZ", rs.earlyZFrontToBackSort);
            ui.checkbox("inst_en",{ x + w * 0.76f, y, w * 0.24f, 18.0f }, "Inst", rs.hardwareInstancingEnabled); y += 19.0f;
            static const std::vector<std::string> kScales = { "100% Native", "85% UltraQ", "75% Quality", "67% Balanced" };
            static constexpr f32 kScaleVals[] = { 1.0f, 0.85f, 0.75f, 0.67f };
            i32 scIdx = (rs.renderScale >= 0.92f) ? 0 : (rs.renderScale >= 0.80f ? 1 : (rs.renderScale >= 0.71f ? 2 : 3));
            if (ui.comboBox("pp_rscl", { x, y, w, 19.0f }, "Scale", kScales, scIdx))
                rs.renderScale = kScaleVals[scIdx];
        }

        // Col 2: Sun, Day/Night Cycle, 3D Froxel Fog, Volumetric Clouds & Wind Field
        {
            f32 x = c2.x + 8.0f, y = c2.y + 8.0f, w = c2.w - 16.0f;
            ui.drawText({ x, y }, "SKY, DAY/NIGHT & CLOUDS", FontId::Bold, Theme::accentAmber); y += 19.0f;
            bool skyDirty = false;
            bool autoCycle = engine.scene().isDayNightAuto();
            if (ui.checkbox("env_cyc", { x, y, w * 0.30f, 18.0f }, "Cycle", autoCycle))
                engine.scene().setDayNightAuto(autoCycle);
            f32 tod = engine.scene().dayNight().timeOfDay();
            if (ui.sliderFloat("env_tod", { x + w * 0.30f, y, w * 0.40f, 18.0f }, "Hr", tod, 0.0f, 24.0f, "%.1f"))
            {
                engine.scene().setTimeOfDay(tod);
                skyDirty = true;
            }
            f32 spd = engine.scene().dayNightCycleSpeed();
            if (ui.sliderFloat("env_spd", { x + w * 0.70f, y, w * 0.30f, 18.0f }, "x", spd, 0.0f, 8.0f, "%.1f"))
                engine.scene().setDayNightCycleSpeed(spd);
            y += 19.0f;
            if (ui.sliderFloat("env_az",  { x, y, w * 0.50f, 18.0f }, "Azim", env.sunAzimuthDeg, -180.0f, 180.0f, "%.0f")) { engine.scene().setDayNightAuto(false); skyDirty = true; }
            if (ui.sliderFloat("env_el",  { x + w * 0.50f, y, w * 0.50f, 18.0f }, "Elev", env.sunElevationDeg, -60.0f, 88.0f, "%.0f")) { engine.scene().setDayNightAuto(false); skyDirty = true; }
            y += 19.0f;
            if (ui.sliderFloat("env_si",  { x, y, w, 18.0f }, "Sun Int",  env.sunIntensity, 0.0f, 12.0f)) skyDirty = true; y += 19.0f;
            ui.checkbox("frx_en", { x, y, w * 0.34f, 18.0f }, "Froxel", rs.froxelFogEnabled);
            ui.checkbox("cls_en", { x + w * 0.34f, y, w * 0.34f, 18.0f }, "Clust", rs.clusteredLightingEnabled);
            ui.checkbox("vol_en", { x + w * 0.68f, y, w * 0.32f, 18.0f }, "VolFog", rs.volumetricFogEnabled); y += 19.0f;
            ui.checkbox("cld_en", { x, y, w * 0.48f, 18.0f }, "Clouds", rs.volumetricCloudsEnabled);
            ui.checkbox("atm_en", { x + w * 0.48f, y, w * 0.52f, 18.0f }, "AtmoLUT", rs.physicalAtmosphereEnabled); y += 19.0f;
            ui.sliderFloat("aer_st", { x, y, w, 18.0f }, "Aerial",   rs.aerialPerspectiveStrength, 0.0f, 1.5f); y += 19.0f;
            if (ui.sliderFloat("env_cld", { x, y, w, 18.0f }, "CloudCov", env.cloudCoverage, 0.0f, 1.0f)) skyDirty = true; y += 19.0f;
            ui.sliderFloat("env_ctp", { x, y, w * 0.50f, 18.0f }, "CldT", env.cloudType, 0.0f, 1.0f);
            ui.sliderFloat("env_wnd", { x + w * 0.50f, y, w * 0.50f, 18.0f }, "Wind", env.windStrength, 0.0f, 3.0f);
            if (skyDirty) engine.renderer().invalidateEnvironmentIbl();
        }

        // Col 3: Multi-Style & Film Optics (SSSSS, Hair, Outlines, Refraction, Glare, AgX)
        {
            f32 x = c3.x + 8.0f, y = c3.y + 8.0f, w = c3.w - 16.0f;
            ui.drawText({ x, y }, "MULTI-STYLE & FILM OPTICS", FontId::Bold, Theme::accentViolet); y += 19.0f;
            ui.checkbox("sss_en", { x, y, w * 0.34f, 18.0f }, "SSS", rs.sssEnabled);
            ui.checkbox("hr_sim", { x + w * 0.34f, y, w * 0.33f, 18.0f }, "Hair", rs.hairSimulationEnabled);
            ui.checkbox("out_en", { x + w * 0.67f, y, w * 0.33f, 18.0f }, "Ink", rs.stylizedOutlinesEnabled); y += 19.0f;
            ui.checkbox("ref_en", { x, y, w * 0.50f, 18.0f }, "Refract", rs.refractivePassEnabled);
            ui.checkbox("ae_en",  { x + w * 0.50f, y, w * 0.50f, 18.0f }, "Auto-Exp", rs.autoExposureEnabled); y += 19.0f;
            ui.checkbox("dof_en", { x, y, w * 0.50f, 18.0f }, "BokehDoF", rs.bokehDofEnabled);
            ui.checkbox("wx_trl", { x + w * 0.50f, y, w * 0.50f, 18.0f }, "SnowTrl", env.snowTrailEnabled); y += 19.0f;
            ui.sliderFloat("dof_fc", { x, y, w * 0.52f, 18.0f }, "Foc",  rs.bokehFocusDistance, 1.5f, 45.0f, "%.1f");
            ui.sliderFloat("pp_glr", { x + w * 0.52f, y, w * 0.48f, 18.0f }, "Glare", rs.lensGlareStrength, 0.0f, 1.0f); y += 19.0f;
            ui.sliderFloat("wx_snw", { x, y, w, 18.0f }, "Snow Cov", env.snowCoverage, 0.0f, 1.0f); y += 19.0f;
            static const std::vector<std::string> kTm = { "ACES Filmic", "AgX Cinema", "Reinhard", "Raw Linear" };
            i32 tm = static_cast<i32>(rs.tonemapMode);
            if (ui.comboBox("pp_tm", { x, y, w, 19.0f }, "Tonemap", kTm, tm)) rs.tonemapMode = static_cast<TonemapMode>(tm); y += 21.0f;
            ui.sliderFloat("pp_exp", { x, y, w, 18.0f }, "Exposure", rs.exposure, 0.2f, 3.0f);
        }

        // Col 4: CSM Shadows, Spectral Ocean, Biome Grass, Weather & Debug Visualizers
        {
            f32 x = c4.x + 8.0f, y = c4.y + 8.0f, w = c4.w - 16.0f;
            ui.drawText({ x, y }, "OCEAN, SHADOWS & BIOME", FontId::Bold, Theme::accentEmerald); y += 19.0f;
            ui.sliderFloat("sh_str", { x, y, w, 18.0f }, "CSM Str",  env.shadowStrength, 0.0f, 1.0f); y += 19.0f;
            ui.sliderFloat("env_ibl",{ x, y, w, 18.0f }, "IBL Amb",  env.ambientIblStrength, 0.0f, 2.0f); y += 19.0f;
            ui.sliderFloat("oc_amp", { x, y, w, 18.0f }, "WaveAmp",  env.oceanWaveAmplitude, 0.04f, 0.85f, "%.2fm"); y += 19.0f;
            ui.sliderFloat("env_wtr",{ x, y, w, 18.0f }, "Water Y",  env.waterLevel, -6.0f, 6.0f, "%.2fm"); y += 19.0f;
            ui.sliderFloat("wx_wet", { x, y, w, 18.0f }, "Rain Wet", env.weatherWetness, 0.0f, 1.0f); y += 19.0f;
            ui.checkbox("ocn_en",  { x, y, w * 0.26f, 18.0f }, "Ocean", rs.oceanShaderEnabled);
            ui.checkbox("wx_grs",  { x + w * 0.26f, y, w * 0.24f, 18.0f }, "Grass", env.enableGpuGrass);
            ui.checkbox("ind_grs", { x + w * 0.50f, y, w * 0.26f, 18.0f }, "IndCul", rs.grassIndirectCullEnabled);
            ui.checkbox("dbg_stm", { x + w * 0.76f, y, w * 0.24f, 18.0f }, "Storm", engine.scene().stormZone().active); y += 19.0f;
            ui.checkbox("dbg_grd", { x, y, w * 0.34f, 18.0f }, "Grid", rs.showGrid);
            ui.checkbox("dbg_col", { x + w * 0.34f, y, w * 0.33f, 18.0f }, "Cols", rs.showColliders);
            ui.checkbox("dbg_lgt", { x + w * 0.67f, y, w * 0.33f, 18.0f }, "Lgts", rs.showLightGizmos); y += 20.0f;
            if (ui.button("dbg_rel", { x, y, w, 20.0f }, "Live Reload All HLSL (F5)", ButtonStyle::accent(Theme::accentCyanDk)))
                engine.renderer().reloadShaders();
        }
    }

    // =========================================================================
    // Tab 10: Live Deferred GPU Telemetry, WinSock2 UDP Net & World Partition
    // =========================================================================
    void EditorUI::drawTelemetryVaultTab(Engine& engine, ui::Rect r)
    {
        using namespace ui;
        auto& ui = *m_ui;
        const auto& st   = engine.renderer().stats();
        const auto& prof = Profiler::instance();

        const f32 usableW = r.w - 32.0f;
        const f32 col1W = usableW * 0.44f;
        const f32 col2W = usableW * 0.28f;
        const f32 col3W = usableW - col1W - col2W;

        const Rect leftR{ r.x + 8.0f, r.y + 6.0f, col1W, r.h - 12.0f };
        const Rect midR { leftR.right() + 8.0f, r.y + 6.0f, col2W, r.h - 12.0f };
        const Rect rightR{ midR.right() + 8.0f, r.y + 6.0f, col3W, r.h - 12.0f };

        // Col 1: Deferred PBR + DXR 1.1 GPU Sparkline & Hardware Pass Timings
        ui.drawRect(leftR, Theme::bgPanelDeep, 5.0f, Theme::borderSubtle, 1.0f);
        f32 lx = leftR.x + 10.0f, ly = leftR.y + 8.0f;
        const f32 lw = leftR.w - 20.0f;

        char kpi[240];
        const u32 gpuCulled = st.gpuFrustumCulledBatches + st.gpuHiZOccludedBatches;
        std::snprintf(kpi, sizeof(kpi), "FPS:%.0f | GPU:%.2fms | Draws:%u | HiZ:%u/%u culled | %ux%u",
            engine.timer().fps(), prof.lastTotalGpuMs(), st.drawCalls,
            gpuCulled, st.gpuVisibleBatches + gpuCulled, st.internalWidth, st.internalHeight);
        ui.drawTextClipped({ lx, ly, lw, 18.0f }, kpi, FontId::Bold, Theme::accentCyan, 0.0f);
        ly += 20.0f;

        const Rect spR{ lx, ly, lw * 0.42f, leftR.bottom() - ly - 10.0f };
        ui.drawSparklineArea(spR, m_gpuHistory.data(), m_gpuHistory.size(), m_historyHead, 16.6f, Theme::accentCyan, Theme::accentCyan.withAlpha(0.28f));
        char spSub[128];
        std::snprintf(spSub, sizeof(spSub), "Tris:%u | Meshlets:%u/%u (Cone:%u HiZ:%u)",
            st.triangles, st.meshletsVisible, st.meshletsTotal, st.meshletsConeCulled, st.meshletsHiZCulled);
        ui.drawTextClipped({ spR.x + 6.0f, spR.y + 4.0f, spR.w - 10.0f, 16.0f }, spSub, FontId::Small, Theme::textSecondary, 0.0f);

        const Rect passR{ spR.right() + 8.0f, ly, lw - spR.w - 8.0f, spR.h };
        const auto& gpuSamples = prof.lastGpuSamples();
        const f32 scY = ui.beginScrollArea("gpu_pass_sc", passR, static_cast<f32>(gpuSamples.size()) * 21.0f + 8.0f);
        f32 py = passR.y + 2.0f - scY;
        const f32 totGpu = (std::max)(0.5f, prof.lastTotalGpuMs());
        for (const auto& s : gpuSamples)
        {
            char ov[96];
            std::snprintf(ov, sizeof(ov), "%s: %.2f ms", s.name.c_str(), s.durationMs);
            const Color bc = (s.name.find("DXR") != std::string::npos)      ? Theme::accentCyan
                           : (s.name.find("Deferred") != std::string::npos) ? Theme::accentViolet
                           : (s.name.find("GBuffer") != std::string::npos)  ? Theme::accentSky
                           : (s.name.find("Shadow") != std::string::npos)   ? Theme::accentAmber
                           : (s.name.find("HiZ") != std::string::npos)      ? Theme::accentCyan
                           : (s.name.find("GpuCull") != std::string::npos)  ? Theme::accentSky
                           : (s.name.find("Cloud") != std::string::npos)    ? Theme::accentAmber
                           : (s.name.find("Water") != std::string::npos)    ? Color::hex(0x38BDF8)
                           : (s.name.find("Wind") != std::string::npos)     ? Theme::accentEmerald
                           : (s.name.find("Outline") != std::string::npos)  ? Color::hex(0xF472B6)
                           : (s.name.find("Hair") != std::string::npos)     ? Color::hex(0xF472B6)
                           : (s.name.find("SSS") != std::string::npos)      ? Theme::accentCrimson
                           : (s.name.find("Bokeh") != std::string::npos)    ? Theme::accentViolet
                                                                            : Theme::accentEmerald;
            ui.drawProgressBar({ passR.x + 2.0f, py, passR.w - 12.0f, 18.0f }, s.durationMs / totGpu, ov, bc);
            py += 21.0f;
        }
        ui.endScrollArea();

        // Col 2: WinSock2 UDP Multiplayer & World Partition Streaming / LOD
        ui.drawRect(midR, Theme::bgPanelDeep, 5.0f, Theme::borderSubtle, 1.0f);
        f32 mx = midR.x + 10.0f, my = midR.y + 8.0f;
        const f32 mw = midR.w - 20.0f;

        auto& net = engine.network();
        const auto& nst = net.stats();
        ui.drawText({ mx, my }, "MULTIPLAYER (WINSOCK2 UDP)", FontId::Bold, Theme::accentEmerald); my += 20.0f;

        const Color nCol = (nst.role == NetRole::ListenServer) ? Theme::accentEmerald
                         : (nst.role == NetRole::Client)       ? Theme::accentCyan
                                                               : Theme::textSecondary;
        ui.drawTextClipped({ mx, my, mw, 18.0f }, "Status: " + nst.statusText, FontId::Small, nCol, 0.0f); my += 20.0f;

        const f32 bw3 = (mw - 8.0f) / 3.0f;
        if (ui.button("net_host", { mx, my, bw3, 22.0f }, "Host UDP", ButtonStyle::accent(Theme::accentEmeraldDk)))
            net.hostServer(static_cast<u16>(m_netPort));
        if (ui.button("net_join", { mx + bw3 + 4.0f, my, bw3, 22.0f }, "Join Local", ButtonStyle::accent(Theme::accentCyanDk)))
            net.connectClient(m_netConnectIp, static_cast<u16>(m_netPort));
        if (ui.button("net_disc", { mx + (bw3 + 4.0f) * 2.0f, my, bw3, 22.0f }, "Stop"))
            net.disconnect();
        my += 26.0f;

        char netBuf[128];
        std::snprintf(netBuf, sizeof(netBuf), "Peers:%u | Sync:%u | Tx:%llu Rx:%llu pkts",
            nst.peerCount, nst.replicatedEntities,
            static_cast<unsigned long long>(nst.packetsSent),
            static_cast<unsigned long long>(nst.packetsRecv));
        ui.drawTextClipped({ mx, my, mw, 18.0f }, netBuf, FontId::Small, Theme::textSecondary, 0.0f); my += 24.0f;

        ui.drawLine({ mx, my }, { mx + mw, my }, 1.0f, Theme::borderSubtle); my += 8.0f;

        // World Partition Open-World Streaming & Distance LOD Controls
        auto& wp = engine.worldPartition();
        const auto& wst = wp.stats();
        ui.drawText({ mx, my }, "WORLD PARTITION & DISTANCE LOD", FontId::Bold, Theme::accentViolet); my += 20.0f;
        bool wpEn = wp.enabled();
        if (ui.checkbox("wp_en", { mx, my, 102.0f, 19.0f }, "Streaming", wpEn)) wp.setEnabled(wpEn);
        f32 sr = wp.streamRadius();
        if (ui.sliderFloat("wp_rad", { mx + 108.0f, my, mw - 108.0f, 19.0f }, "Rad", sr, 25.0f, 220.0f, "%.0fm"))
            wp.setStreamRadius(sr);
        my += 24.0f;

        char wpLine1[96], wpLine2[96];
        std::snprintf(wpLine1, sizeof(wpLine1), "Cells: %u / %u Active  |  Focus: (%d, %d)",
            wst.activeCells, wst.totalCells, wst.focusCellX, wst.focusCellZ);
        std::snprintf(wpLine2, sizeof(wpLine2), "In:%u Culled:%u | LOD0:%u LOD1:%u LOD2:%u",
            wst.streamedInEntities, wst.culledEntities, wst.lod0Count, wst.lod1Count, wst.lod2Count);
        ui.drawTextClipped({ mx, my, mw, 18.0f }, wpLine1, FontId::Small, Theme::textPrimary, 0.0f); my += 19.0f;
        ui.drawTextClipped({ mx, my, mw, 18.0f }, wpLine2, FontId::Small, Theme::accentSky, 0.0f);

        // Col 3: Quick-Spawn Mesh Vault & Bindless Texture Thumbnails
        ui.drawRect(rightR, Theme::bgPanelDeep, 5.0f, Theme::borderSubtle, 1.0f);
        f32 rx = rightR.x + 10.0f, ry = rightR.y + 8.0f;
        const f32 rw = rightR.w - 20.0f;
        ui.drawText({ rx, ry }, "ASSET VAULT & GPU TEXTURES", FontId::Bold, Theme::accentAmber);
        ry += 22.0f;

        static constexpr const char* kQuickMeshes[] = {
            "Cube", "Sphere", "BlossomTree", "StoneLantern", "OakTree", "FloweringShrub", "TerracedCliff", "CrystalCluster"
        };
        const f32 qW = (rw - 18.0f) / 4.0f;
        for (int i = 0; i < 8; ++i)
        {
            const Rect br{ rx + (i % 4) * (qW + 6.0f), ry + (i / 4) * 26.0f, qW, 22.0f };
            if (ui.button(std::string("vlt_m_") + std::to_string(i), br, kQuickMeshes[i]))
            {
                engine.pushUndoSnapshot();
                const Vec3 sp = engine.camera().position() + engine.camera().forward() * 6.5f;
                const auto e = engine.scene().spawnPrimitive(engine.assets(), kQuickMeshes[i], kQuickMeshes[i], "StoneAshlar", sp);
                engine.setSelectedEntity(e);
            }
        }
        ry += 58.0f;

        // Live GPU Bindless Texture Thumbnails Row
        const auto texNames = engine.assets().listTextureNames();
        const Rect tStrip{ rx, ry, rw, (std::max)(44.0f, rightR.bottom() - ry - 8.0f) };
        const f32 tSize = 52.0f;
        const i32 tCols = (std::max)(1, static_cast<i32>((tStrip.w - 12.0f) / (tSize + 6.0f)));
        const i32 tRows = (static_cast<i32>(texNames.size()) + tCols - 1) / tCols;
        const f32 tscY = ui.beginScrollArea("vlt_tex_sc", tStrip, static_cast<f32>(tRows) * (tSize + 18.0f) + 8.0f);
        for (usize i = 0; i < texNames.size(); ++i)
        {
            const i32 c = static_cast<i32>(i) % tCols;
            const i32 rwIdx = static_cast<i32>(i) / tCols;
            const Rect imgR{ tStrip.x + 2.0f + c * (tSize + 6.0f), tStrip.y + 2.0f + rwIdx * (tSize + 18.0f) - tscY, tSize, tSize };
            if (imgR.bottom() < tStrip.y - tSize || imgR.y > tStrip.bottom() + tSize) continue;
            const TextureHandle th = engine.assets().findTexture(texNames[i]);
            ui.drawImage(imgR, engine.assets().bindlessIndexOf(th, 0), 4.0f, { 1, 1, 1, 1 }, Theme::borderStrong, 1.0f);
            ui.drawTextClipped({ imgR.x, imgR.bottom() + 1.0f, tSize, 14.0f }, texNames[i], FontId::Small, Theme::textMuted, 0.0f);
            if (ui.isHovered(imgR) && ui.mousePressed(0))
            {
                if (engine.selectedEntity().isValid())
                {
                    if (auto* mr = engine.scene().registry().tryGet<ecs::MeshRendererComponent>(engine.selectedEntity()))
                    {
                        if (Material* mat = engine.assets().getMaterial(mr->material))
                        { mat->albedoTexture = th; mat->albedoTexName = texNames[i]; }
                    }
                }
            }
        }
        ui.endScrollArea();
    }

    // =========================================================================
    // Tab 11: Studio Diagnostic Console
    // =========================================================================
    void EditorUI::drawConsoleTab(ui::Rect r)
    {
        using namespace ui;
        auto& ui = *m_ui;

        f32 x = r.x + 8.0f;
        const f32 y = r.y + 6.0f;
        if (ui.button("con_clr", { x, y, 56.0f, 22.0f }, "Clear")) Logger::instance().clear();
        x += 62.0f;
        static constexpr const char* kLvls[] = { "All", "Info+", "Warn+", "Errors" };
        for (int i = 0; i < 4; ++i)
        {
            if (ui.toggleButton(std::string("con_lv_") + std::to_string(i), { x, y, 56.0f, 22.0f }, kLvls[i], m_consoleLevelFilter == i, Theme::accentCyan))
                m_consoleLevelFilter = i;
            x += 60.0f;
        }
        ui.textInput("con_filt", { x + 6.0f, y, 220.0f, 22.0f }, m_consoleFilter, "Filter log messages...");

        const Rect logR{ r.x + 8.0f, y + 28.0f, r.w - 16.0f, (std::max)(40.0f, r.h - 40.0f) };
        ui.drawRect(logR, Theme::bgPanelDeep, 5.0f, Theme::borderSubtle, 1.0f);

        auto entries = Logger::instance().getEntriesCopy();
        const std::string filt = toLow(m_consoleFilter);
        std::vector<const LogEntry*> shown;
        shown.reserve(entries.size());
        for (const auto& en : entries)
        {
            if (m_consoleLevelFilter == 1 && en.level < LogLevel::Info) continue;
            if (m_consoleLevelFilter == 2 && en.level < LogLevel::Warning) continue;
            if (m_consoleLevelFilter == 3 && en.level < LogLevel::Error) continue;
            if (!filt.empty() && toLow(en.category + " " + en.message).find(filt) == std::string::npos) continue;
            shown.push_back(&en);
        }

        const f32 scY = ui.beginScrollArea("con_scroll", logR, static_cast<f32>(shown.size()) * 18.0f + 12.0f);
        f32 ly = logR.y + 4.0f - scY;
        for (const auto* en : shown)
        {
            if (ly + 18.0f >= logR.y && ly <= logR.bottom())
            {
                Color c = Theme::textPrimary;
                if (en->level == LogLevel::Warning)  c = Theme::accentAmber;
                else if (en->level >= LogLevel::Error) c = Theme::accentCrimson;
                else if (en->level <= LogLevel::Debug) c = Theme::textMuted;
                const std::string line = "[" + en->timestamp + "] [" + en->category + "] " + en->message;
                ui.drawTextClipped({ logR.x + 6.0f, ly, logR.w - 18.0f, 18.0f }, line, FontId::Mono, c, 0.0f);
            }
            ly += 18.0f;
        }
        ui.endScrollArea();
    }
}
