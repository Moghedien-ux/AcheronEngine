#include <Acheron/Application/Engine.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Core/Profiler.h>
#include <Acheron/Gameplay/SaveGameManager.h>
#include <Acheron/Scene/RealmTemplate.h>
#include <Acheron/Scene/SceneSerializer.h>
#include <Acheron/VFX/EmberVFX.h>
#include <Acheron/World/WaterSystem.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <unordered_map>

namespace acheron
{
    Engine::Engine(const EngineLaunchOptions& options)
        : m_options(options)
    {
        ACH_LOG_INFO("Engine", "Booting Acheron Engine 15.0 (DX12 Froxel Fog / 3D Clustered Lights / DDGI + SSGI / TSR Upscaler / Mesh Shaders / DXR 1.1 / C++23)...");

        if (auto pRes = m_projectManager.initializeDefaultWorkspace(); !pRes)
        {
            ACH_LOG_WARN("Project", "Workspace init warning: {}", pRes.error());
        }

        WindowDesc wDesc{};
        wDesc.width  = options.width;
        wDesc.height = options.height;
        wDesc.title  = options.standaloneMode
            ? L"Acheron Engine 15.0 — Standalone Runtime"
            : L"Acheron Studio 15.0 — General-Purpose DirectX 12 Open-World & DXR 1.1 Engine";
        wDesc.hIcon  = options.hIcon;
        m_window = std::make_unique<Window>(wDesc, m_eventBus);
        m_input  = std::make_unique<Input>(m_window->handle());
        m_window->setWheelCallback([this](f32 delta) { m_input->onMouseWheel(delta); });

        m_audio = std::make_unique<AudioEngine>();
        m_audio->initialize();

        rhi::DeviceDesc devDesc{};
        devDesc.enableDebugLayer    = options.enableD3DDebug;
        devDesc.enableGpuValidation = options.enableGpuValidation;
        m_device = std::make_unique<rhi::D3D12Device>(devDesc);

        const auto ext = m_window->extent();
        m_swapChain = std::make_unique<rhi::D3D12SwapChain>(
            *m_device, m_window->handle(), ext.width, ext.height, options.vsync, options.enableHdr10);

        m_assets   = std::make_unique<AssetManager>(*m_device);
        m_assets->initializeBuiltins();

        // Auto-load any project .achmat material files into AssetManager
        for (const auto& matEntry : m_projectManager.listFilesWithExtension(".achmat"))
        {
            (void)m_projectManager.loadMaterialAsset(matEntry.fullPath, *m_assets);
        }

        m_scene    = std::make_unique<Scene>("Citadel Highland Valley");
        m_physics  = std::make_unique<PhysicsWorld>(m_eventBus);
        m_renderer = std::make_unique<SceneRenderer>(*m_device, *m_swapChain);
        if (options.initialDebugView > 0 && options.initialDebugView <= 14)
        {
            m_renderer->settings().debugViewMode = static_cast<DebugViewMode>(options.initialDebugView);
        }
        if (options.enableBokehDof)
        {
            m_renderer->settings().bokehDofEnabled = true;
        }
        if (options.renderScale >= 0.50f && options.renderScale <= 1.0f)
        {
            m_renderer->settings().renderScale = options.renderScale;
        }
        if (m_swapChain->isHdr10Active())
        {
            m_renderer->settings().hdr10OutputEnabled = true;
            m_renderer->settings().hdr10PeakNits      = m_swapChain->hdrPeakNits();
        }

        m_editorUI = std::make_unique<EditorUI>(*m_device, m_window->handle(), m_swapChain->format());
        m_editorUI->setInitialBottomTab(options.initialBottomTab);
        if (options.standaloneMode)
        {
            m_editorUI->minimalUiMode = true;
        }

        // Pre-compile default Prism Node Shader Graph presets directly via live DXC SM 6.0
        {
            auto magma = PrismGraph::createMoltenMagmaPreset();
            (void)magma.compileAndApply(*m_renderer, *m_assets);
            m_prismGraph = PrismGraph::createHoloShieldPreset();
            (void)m_prismGraph.compileAndApply(*m_renderer, *m_assets);
        }

        m_window->setMessageHook([this](HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
            return m_editorUI && m_editorUI->handleWin32Message(hwnd, msg, wp, lp);
        });

        m_eventBus.subscribe<WindowResizedEvent>([this](const WindowResizedEvent& e) {
            if (m_renderer && e.width > 0 && e.height > 0) m_renderer->onResize(e.width, e.height);
        });

        m_eventBus.subscribe<FileDroppedEvent>([this](const FileDroppedEvent& e) {
            handleFileDrop(e.path);
        });

        m_eventBus.subscribe<CollisionEvent>([this](const CollisionEvent& e) {
            if (m_audio) m_audio->playCollisionImpact(e.impulse);
            if (m_mode == EngineMode::Play)
            {
                auto ctx = buildGameplayContext();
                const auto eA = ecs::EntityId::unpack(e.entityA);
                const auto eB = ecs::EntityId::unpack(e.entityB);
                if (eA.isValid() && m_scene->registry().isAlive(eA))
                {
                    if (auto* vc = m_scene->registry().tryGet<ecs::VesselComponent>(eA); vc && vc->instance)
                        vc->instance->onCollision(ctx, eB, e.impulse);
                }
                if (eB.isValid() && m_scene->registry().isAlive(eB))
                {
                    if (auto* vc = m_scene->registry().tryGet<ecs::VesselComponent>(eB); vc && vc->instance)
                        vc->instance->onCollision(ctx, eA, e.impulse);
                }
            }
        });

        if (!options.initialScenePath.empty())
        {
            loadPreset(options.initialPreset); // Ensure default landscape/nav buffers exist if scene references them
            loadSceneFromPath(options.initialScenePath);
        }
        else
        {
            loadPreset(options.initialPreset);
        }

        if (options.initialTimeOfDay >= 0.0f && m_scene)
        {
            m_scene->setTimeOfDay(options.initialTimeOfDay);
            m_scene->setDayNightAuto(true);
        }

        if (options.startInPlayMode || options.standaloneMode)
        {
            enterPlayMode();
        }

        ACH_LOG_INFO("Engine", "Acheron Studio 15.0 ready ({} C++ gameplay classes, Froxel + Clustered + DDGI + SSGI + TSR + DXR 1.1: {}, UI: Native DX12 SDF).",
            ClassRegistry::instance().listAll().size(),
            m_renderer->isDxrSupported() ? "Active" : "Fallback");
    }

    Engine::~Engine()
    {
        if (m_cppBuildThread.joinable()) m_cppBuildThread.join();
        if (m_device) m_device->waitForGpuIdle();
        m_editorUI.reset();
        m_renderer.reset();
        m_scene.reset();
        m_assets.reset();
        m_swapChain.reset();
        m_device.reset();
        m_audio.reset();
        m_window.reset();
    }

    GameplayContext Engine::buildGameplayContext()
    {
        GameplayContext ctx{};
        ctx.scene             = m_scene.get();
        ctx.assets            = m_assets.get();
        ctx.physics           = m_physics.get();
        ctx.audio             = m_audio.get();
        ctx.input             = m_input.get();
        ctx.debug             = &m_debugRenderer;
        ctx.elapsedTime       = m_simElapsedTime;
        ctx.inputCapturedByUi = m_editorUI && (m_editorUI->wantsCaptureKeyboard() || m_editorUI->wantsCaptureMouse());

        ctx.addScore = [this](i32 pts) {
            if (auto* dir = m_scene->directive())
            {
                auto inner = buildGameplayContext();
                dir->onScoreAdded(inner, pts);
            }
        };
        ctx.postBanner = [this](const std::string& msg) {
            if (auto* dir = m_scene->directive()) dir->postBanner(msg, 2.8f);
        };
        ctx.launchOrb = [this](const Vec3& origin, const Vec3& dir) {
            launchProjectileFrom(origin, dir);
        };
        return ctx;
    }

    ScriptHostContext Engine::buildScriptHostContext(ecs::EntityId self, f32 dt)
    {
        ScriptHostContext host{};
        host.scene       = m_scene.get();
        host.assets      = m_assets.get();
        host.audio       = m_audio.get();
        host.input       = m_input.get();
        host.self        = self;
        host.elapsedTime = m_simElapsedTime;
        host.deltaTime   = dt;
        host.onBanner    = [this](const std::string& msg) {
            if (auto* dir = m_scene->directive()) dir->postBanner(msg, 2.8f);
        };
        host.onAddScore  = [this](i32 pts) {
            if (auto* dir = m_scene->directive())
            {
                auto inner = buildGameplayContext();
                dir->onScoreAdded(inner, pts);
            }
        };
        return host;
    }

    void Engine::ensureScriptCompiled(ecs::EntityId entity, ecs::ScriptComponent& sc, bool forceReload)
    {
        if (sc.scriptPath.empty()) return;
        const auto resolved = m_projectManager.resolvePath(sc.scriptPath);
        std::error_code ec;
        if (!std::filesystem::exists(resolved, ec))
        {
            sc.compileOk = false;
            sc.lastError = "Script file not found: " + sc.scriptPath;
            return;
        }

        const auto wt = std::filesystem::last_write_time(resolved, ec);
        const i64 stamp = ec ? 0ll : static_cast<i64>(wt.time_since_epoch().count());
        if (!forceReload && sc.vm && sc.compileOk && sc.lastWriteStamp == stamp) return;

        auto src = m_projectManager.readTextFile(resolved);
        if (!src)
        {
            sc.compileOk = false;
            sc.lastError = src.error();
            return;
        }

        if (!sc.vm) sc.vm = std::make_shared<AcheronScriptVM>();
        auto compRes = sc.vm->compile(*src, resolved.filename().string());
        sc.lastWriteStamp = stamp;
        if (!compRes)
        {
            sc.compileOk = false;
            sc.lastError = compRes.error();
            ACH_LOG_ERROR("Script", "Compile error in '{}': {}", sc.scriptPath, sc.lastError);
            return;
        }

        sc.compileOk = true;
        sc.lastError.clear();
        sc.started   = false;
        if (forceReload)
        {
            ACH_LOG_INFO("Script", "Hot-reloaded '{}' on entity #{}.", sc.scriptPath, entity.index);
        }
    }

    void Engine::reloadScriptFile(const std::string& scriptPath)
    {
        const auto targetCanon = std::filesystem::weakly_canonical(m_projectManager.resolvePath(scriptPath));
        u32 count = 0;
        m_scene->registry().each<ecs::ScriptComponent>([&](ecs::EntityId e, ecs::ScriptComponent& sc) {
            if (sc.scriptPath.empty()) return;
            std::error_code ec;
            const auto curCanon = std::filesystem::weakly_canonical(m_projectManager.resolvePath(sc.scriptPath), ec);
            if (!ec && curCanon == targetCanon)
            {
                ensureScriptCompiled(e, sc, true);
                ++count;
            }
        });
        if (count > 0)
        {
            ACH_LOG_INFO("Script", "Live hot-reloaded '{}' across {} active entit{}.",
                scriptPath, count, count == 1 ? "y" : "ies");
        }
    }

    void Engine::updateScripts(f32 dt, bool runUpdate)
    {
        m_scriptHotReloadTimer -= m_timer.unscaledDeltaTime();
        const bool pollDisk = (m_scriptHotReloadTimer <= 0.0f);
        if (pollDisk) m_scriptHotReloadTimer = 0.45f;

        std::vector<ecs::EntityId> scriptEntities;
        m_scene->registry().each<ecs::ScriptComponent>([&](ecs::EntityId e, ecs::ScriptComponent&) {
            scriptEntities.push_back(e);
        });

        for (const auto e : scriptEntities)
        {
            if (!m_scene->registry().isAlive(e)) continue;
            const auto* tag = m_scene->registry().tryGet<ecs::TagComponent>(e);
            if (tag && !tag->active) continue;
            auto* sc = m_scene->registry().tryGet<ecs::ScriptComponent>(e);
            if (!sc || !sc->enabled || sc->scriptPath.empty()) continue;

            if (pollDisk || !sc->vm)
            {
                ensureScriptCompiled(e, *sc, false);
            }
            if (!sc->compileOk || !sc->vm || !runUpdate) continue;

            auto host = buildScriptHostContext(e, dt);
            if (!sc->started)
            {
                sc->started = true;
                if (sc->vm->hasFunction("onStart"))
                {
                    auto r = sc->vm->callFunction("onStart", {}, host);
                    if (!r) sc->lastError = r.error();
                }
            }
            if (sc->vm->hasFunction("onUpdate"))
            {
                auto r = sc->vm->callFunction("onUpdate", { ScriptValue::makeNumber(dt) }, host);
                if (!r) sc->lastError = r.error();
            }
        }
    }

    void Engine::snapEntityToGround(ecs::EntityId entity)
    {
        if (!entity.isValid() || !m_scene->registry().isAlive(entity)) return;
        auto* tr = m_scene->registry().tryGet<ecs::TransformComponent>(entity);
        if (!tr) return;

        pushUndoSnapshot();
        const f32 groundY = m_scene->sampleGroundHeight(tr->worldPosition.x, tr->worldPosition.z);
        f32 bottomOffset = 0.0f;
        if (const auto* mr = m_scene->registry().tryGet<ecs::MeshRendererComponent>(entity))
        {
            if (const Mesh* m = m_assets->getMesh(mr->mesh); m && m->bounds().isValid())
            {
                bottomOffset = -m->bounds().min.y * tr->scale.y;
            }
        }
        tr->position.y = groundY + bottomOffset;
        m_scene->updateWorldTransforms();
        ACH_LOG_INFO("Editor", "Snapped entity to terrain surface (Y = {:.2f}).", tr->position.y);
    }

    void Engine::saveCameraBookmark(u32 slot)
    {
        slot %= 4;
        m_bookmarks[slot].valid  = true;
        m_bookmarks[slot].eye    = m_camera.position();
        m_bookmarks[slot].target = m_camera.position() + m_camera.forward() * 10.0f;
        ACH_LOG_INFO("Camera", "Saved Camera Bookmark {} at ({:.1f}, {:.1f}, {:.1f}).",
            slot + 1, m_bookmarks[slot].eye.x, m_bookmarks[slot].eye.y, m_bookmarks[slot].eye.z);
    }

    void Engine::recallCameraBookmark(u32 slot)
    {
        slot %= 4;
        if (!m_bookmarks[slot].valid) return;
        m_camera.lookAt(m_bookmarks[slot].eye, m_bookmarks[slot].target);
    }

    std::string Engine::cppBuildStatus() const
    {
        std::lock_guard<std::mutex> lk(m_cppBuildMutex);
        return m_cppBuildStatus;
    }

    void Engine::triggerCppRebuildAsync()
    {
        if (m_cppBuildRunning.exchange(true)) return;
        if (m_cppBuildThread.joinable()) m_cppBuildThread.join();

        {
            std::lock_guard<std::mutex> lk(m_cppBuildMutex);
            m_cppBuildStatus = "Building C++ Project (cmake --build build)...";
        }
        ACH_LOG_INFO("Build", "Starting background C++23 build (cmake --build build)...");

        m_cppBuildThread = std::thread([this]() {
            FILE* pipe = _popen("cmake --build build 2>&1", "r");
            if (!pipe)
            {
                std::lock_guard<std::mutex> lk(m_cppBuildMutex);
                m_cppBuildStatus = "Failed to invoke cmake.";
                m_cppBuildRunning.store(false);
                ACH_LOG_ERROR("Build", "Could not spawn cmake process.");
                return;
            }

            char buf[512];
            while (std::fgets(buf, sizeof(buf), pipe) != nullptr)
            {
                std::string line(buf);
                while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
                if (!line.empty()) ACH_LOG_INFO("Build", "{}", line);
            }
            const int exitCode = _pclose(pipe);

            {
                std::lock_guard<std::mutex> lk(m_cppBuildMutex);
                m_cppBuildStatus = (exitCode == 0)
                    ? "Build Succeeded (Exit 0)"
                    : ("Build Failed (Exit " + std::to_string(exitCode) + ")");
            }
            if (exitCode == 0) ACH_LOG_INFO("Build", "Background C++ build succeeded!");
            else               ACH_LOG_ERROR("Build", "Background C++ build failed (code {}).", exitCode);
            m_cppBuildRunning.store(false);
        });
    }

    void Engine::loadPreset(ScenePreset preset)
    {
        if (m_mode != EngineMode::Edit) stopPlayMode();
        m_scene->loadPreset(preset, *m_assets);
        m_selectedEntity  = ecs::kNullEntity;
        m_possessedAvatar = ecs::kNullEntity;

        for (const auto e : m_scene->registry().entities())
        {
            const auto* tag = m_scene->registry().tryGet<ecs::TagComponent>(e);
            if (tag && (tag->name == "Player_Sentinel" || tag->name == "Player_Survivor" ||
                        tag->name == "Player_Striker"  || tag->name == "Player_Solaria" ||
                        tag->name == "WreckingSphere"  || tag->name == "Explorer_Sentinel" ||
                        tag->name == "Star_Helios"))
            {
                m_selectedEntity = e;
                break;
            }
        }
        m_undoStack.clear();
        m_redoStack.clear();
        m_camera.reset();

        if (const auto* tpl = RealmTemplateRegistry::instance().findByPresetId(static_cast<u32>(preset)))
            m_camera.lookAt(tpl->defaultCameraEye, tpl->defaultCameraTarget);
        else if (preset == ScenePreset::PbrShowcase)
            m_camera.lookAt({ -2.2f, 3.3f, -11.4f }, { 0.4f, 1.8f, 3.2f });
        else if (preset == ScenePreset::SiberianAbyss)
            m_camera.lookAt({ -1.8f, 2.7f, -9.6f }, { 0.2f, 1.8f, 3.8f });
        else if (preset == ScenePreset::GlacialTomb)
            m_camera.lookAt({ -3.2f, 3.6f, -11.2f }, { 0.2f, 1.9f, 4.5f });
        else if (preset == ScenePreset::EclipseRitual)
            m_camera.lookAt({ -2.0f, 3.3f, -10.8f }, { 0.5f, 1.8f, 4.6f });
        else if (preset == ScenePreset::StormRoyale)
            m_camera.lookAt({ -4.0f, 4.4f, -12.8f }, { 0.2f, 2.2f, 4.5f });
        else if (preset == ScenePreset::OutdoorTerrain)
        {
            const f32 ey = (std::max)(6.8f, m_scene->sampleGroundHeight(-1.2f, -10.2f) + 3.2f);
            const f32 ty = m_scene->sampleGroundHeight(0.0f, 6.0f) + 2.4f;
            m_camera.lookAt({ -1.2f, ey, -10.2f }, { 0.0f, ty, 6.0f });
        }
        else if (preset == ScenePreset::SolarOrrery)
            m_camera.lookAt({ 0.0f, 4.4f, -12.5f }, { 0.0f, 1.4f, 2.0f });
        else if (preset == ScenePreset::ArenaRelicTrial)
            m_camera.lookAt({ 0.0f, 5.2f, -14.5f }, { 0.0f, 1.5f, 1.5f });

        // Assign open-world streaming cells & warm up Ember fire/sparks + pre-compile scripts
        m_worldPartition.assignCells(*m_scene, 24.0f);
        for (int i = 0; i < 45; ++i) EmberVFXSystem::update(*m_scene, 0.033f, static_cast<f32>(i) * 0.033f);
        updateScripts(0.0f, false);
        m_renderer->invalidateEnvironmentIbl();
        m_renderer->resetTemporalAndWorldCaches();
    }

    void Engine::rebuildLandscapeGpuMesh()
    {
        if (!m_scene->landscape().active) return;
        m_renderer->commandContext().waitForAllFrames();
        m_device->waitForGpuIdle();
        m_scene->landscape().rebuildAndUpload(*m_assets, "CitadelLandscape");
        m_renderer->invalidateGrassField();
        m_landscapeDirty = false;
    }

    void Engine::createNewEmptyScene()
    {
        if (m_mode != EngineMode::Edit) stopPlayMode();
        m_scene->clear();
        m_scene->setName("Untitled Realm");
        m_scene->setDirectiveClass("FreeRoamDirective");
        m_scene->environment() = EnvironmentSettings{};
        m_scene->spawnPrimitive(*m_assets, "Ground", "Cube", "StudioGrid",
            { 0.0f, -0.25f, 0.0f }, { 24.0f, 0.5f, 24.0f }, ecs::BodyType::Static, 1000.0f);
        m_scene->spawnCharacter(*m_assets, "Player_Sentinel", { 0.0f, 0.0f, -3.0f }, "SentinelAvatar", "Idle");
        m_scene->updateAnimations(0.0f, *m_assets, false);
        m_scene->updateWorldTransforms();
        m_selectedEntity = ecs::kNullEntity;
        m_undoStack.clear();
        m_redoStack.clear();
        m_renderer->resetTemporalAndWorldCaches();
    }

    void Engine::enterPlayMode()
    {
        if (m_mode != EngineMode::Edit) return;
        m_playModeSnapshot = SceneSerializer::serializeToString(*m_scene, *m_assets);
        m_physics->resetAccumulator();
        m_simElapsedTime = 0.0f;
        m_mode = EngineMode::Play;

        auto ctx = buildGameplayContext();
        auto* dir = m_scene->directive();
        if (dir) dir->onRealmBegin(ctx);

        m_possessedAvatar = m_scene->findPrimaryAvatar();
        if (dir && dir->autoPossessAvatar && !m_possessedAvatar.isValid() && !dir->defaultAvatarClass.empty())
        {
            m_possessedAvatar = m_scene->spawnCharacter(*m_assets, "Player_Avatar", { 0.0f, 0.0f, -4.0f }, dir->defaultAvatarClass, "Idle");
        }
        m_useAvatarCamera = (dir && dir->autoPossessAvatar && m_possessedAvatar.isValid());

        // Invoke onSpawn on every VesselComponent
        m_scene->registry().each<ecs::VesselComponent>([&](ecs::EntityId e, ecs::VesselComponent& vc) {
            if (!vc.instance && !vc.className.empty()) vc.instantiate(vc.className, e);
            if (vc.instance)
            {
                vc.instance->bindEntity(e);
                vc.instance->onSpawn(ctx);
                vc.spawned = true;
            }
        });

        // Reset & Trigger BeginPlay on all Conduit Visual Scripting Graphs
        m_scene->registry().each<ecs::ConduitComponent>([&](ecs::EntityId e, ecs::ConduitComponent& cc) {
            cc.graph.resetRuntimeState();
            cc.graph.triggerBeginPlay(e, ctx);
        });

        // Compile & Reset all AcheronScript (.achs) Components and run onStart()
        m_scene->registry().each<ecs::ScriptComponent>([&](ecs::EntityId e, ecs::ScriptComponent& sc) {
            if (!sc.enabled || sc.scriptPath.empty()) return;
            ensureScriptCompiled(e, sc, false);
            if (sc.compileOk && sc.vm)
            {
                sc.vm->resetState();
                sc.started = true;
                if (sc.vm->hasFunction("onStart"))
                {
                    auto host = buildScriptHostContext(e, 0.0f);
                    auto r = sc.vm->callFunction("onStart", {}, host);
                    if (!r) sc.lastError = r.error();
                }
            }
        });

        ACH_LOG_INFO("Engine", "Play Mode started (Directive: {}, Avatar camera: {}).",
            m_scene->directiveClassName(), m_useAvatarCamera ? "Active" : "FreeCam");
    }

    void Engine::togglePauseMode()
    {
        if (m_mode == EngineMode::Play) m_mode = EngineMode::Paused;
        else if (m_mode == EngineMode::Paused) m_mode = EngineMode::Play;
    }

    void Engine::stepSingleFrame()
    {
        if (m_mode == EngineMode::Edit)
        {
            enterPlayMode();
            m_mode = EngineMode::Paused;
        }
        m_stepRequested = true;
    }

    void Engine::stopPlayMode()
    {
        if (m_mode == EngineMode::Edit) return;
        auto ctx = buildGameplayContext();
        if (auto* dir = m_scene->directive()) dir->onRealmEnd(ctx);

        m_mode = EngineMode::Edit;
        m_possessedAvatar = ecs::kNullEntity;
        if (!m_playModeSnapshot.empty())
        {
            (void)SceneSerializer::deserializeFromString(m_playModeSnapshot, *m_scene, *m_assets);
            m_playModeSnapshot.clear();
        }
        m_selectedEntity = ecs::kNullEntity;
        ACH_LOG_INFO("Engine", "Stopped Play Mode (scene restored to edit state).");
    }

    void Engine::pushUndoSnapshot()
    {
        if (m_mode != EngineMode::Edit) return;
        m_undoStack.push_back(SceneSerializer::serializeToString(*m_scene, *m_assets));
        if (m_undoStack.size() > kMaxUndoDepth) m_undoStack.pop_front();
        m_redoStack.clear();
    }

    void Engine::undo()
    {
        if (m_undoStack.empty() || m_mode != EngineMode::Edit) return;
        m_redoStack.push_back(SceneSerializer::serializeToString(*m_scene, *m_assets));
        const std::string snap = std::move(m_undoStack.back());
        m_undoStack.pop_back();
        (void)SceneSerializer::deserializeFromString(snap, *m_scene, *m_assets);
        m_selectedEntity = ecs::kNullEntity;
        ACH_LOG_INFO("Editor", "Undo applied.");
    }

    void Engine::redo()
    {
        if (m_redoStack.empty() || m_mode != EngineMode::Edit) return;
        m_undoStack.push_back(SceneSerializer::serializeToString(*m_scene, *m_assets));
        const std::string snap = std::move(m_redoStack.back());
        m_redoStack.pop_back();
        (void)SceneSerializer::deserializeFromString(snap, *m_scene, *m_assets);
        m_selectedEntity = ecs::kNullEntity;
        ACH_LOG_INFO("Editor", "Redo applied.");
    }

    void Engine::saveSceneToPath(const std::string& path)
    {
        auto res = SceneSerializer::saveToFile(*m_scene, *m_assets, path);
        if (!res) ACH_LOG_ERROR("Scene", "{}", res.error());
    }

    void Engine::loadSceneFromPath(const std::string& path)
    {
        if (m_mode != EngineMode::Edit) stopPlayMode();
        auto res = SceneSerializer::loadFromFile(path, *m_scene, *m_assets);
        if (!res) ACH_LOG_ERROR("Scene", "{}", res.error());
        else
        {
            m_selectedEntity = ecs::kNullEntity;
            m_renderer->invalidateEnvironmentIbl();
            m_renderer->resetTemporalAndWorldCaches();
        }
    }

    void Engine::importObjFromPath(const std::string& path)
    {
        auto res = m_assets->loadObjAsset(path);
        if (!res) { ACH_LOG_ERROR("Assets", "{}", res.error()); return; }
        const Mesh* mesh = m_assets->getMesh(res->mesh);
        if (!mesh) return;
        pushUndoSnapshot();

        const AABB box = mesh->bounds();
        f32 minX = box.isValid() ? box.min.x : -0.5f, maxX = box.isValid() ? box.max.x : 0.5f;
        f32 minY = box.isValid() ? box.min.y :  0.0f, maxY = box.isValid() ? box.max.y : 1.0f;
        f32 minZ = box.isValid() ? box.min.z : -0.5f, maxZ = box.isValid() ? box.max.z : 0.5f;
        const f32 maxDim = (std::max)({ maxX - minX, maxY - minY, maxZ - minZ, 1e-4f });
        const f32 autoScale = (maxDim > 6.0f || maxDim < 0.25f) ? (2.0f / maxDim) : 1.0f;
        if (std::abs(autoScale - 1.0f) > 1e-4f)
            ACH_LOG_INFO("Assets", "Auto-scaled imported OBJ '{}' by {:.4f} (raw max extent {:.2f}m -> 2.0m).", res->meshName, autoScale, maxDim);

        Vec3 p = m_camera.position() + m_camera.forward() * 6.0f;
        const f32 groundY = m_scene->sampleGroundHeight(p.x, p.z);
        p.x -= 0.5f * (minX + maxX) * autoScale;
        p.z -= 0.5f * (minZ + maxZ) * autoScale;
        p.y  = groundY - minY * autoScale;

        const auto e = m_scene->createEntity(res->meshName);
        auto& tr = m_scene->registry().get<ecs::TransformComponent>(e);
        tr.position = p;
        tr.scale    = { autoScale, autoScale, autoScale };

        ecs::MeshRendererComponent mr;
        mr.mesh                    = res->mesh;
        mr.material                = res->primaryMaterial;
        mr.meshName                = res->meshName;
        mr.materialName            = res->primaryMaterialName;
        mr.useMeshSubmeshMaterials = true;
        mr.castShadows             = true;
        m_scene->registry().emplace<ecs::MeshRendererComponent>(e, std::move(mr));

        m_scene->updateWorldTransforms();
        m_selectedEntity = e;
    }

    void Engine::importGltfFromPath(const std::string& path)
    {
        auto res = m_assets->loadGltfAsset(path);
        if (!res) { ACH_LOG_ERROR("Assets", "{}", res.error()); return; }
        pushUndoSnapshot();

        // Evaluate posed bounds across all meshes so cm/mm or huge models auto-scale, center, and ground cleanly
        struct CachedSkin { std::array<Mat4, kMaxBones> mats; bool valid{ false }; };
        std::unordered_map<u64, CachedSkin> skinCache;
        f32 minX = 1e9f, maxX = -1e9f, minY = 1e9f, maxY = -1e9f, minZ = 1e9f, maxZ = -1e9f;

        for (const auto& item : res->meshes)
        {
            const Mesh* m = m_assets->getMesh(item.mesh);
            if (!m) continue;

            const CachedSkin* cached = nullptr;
            if (item.skeleton.isValid())
            {
                const std::string& clipName = !item.defaultClipName.empty()
                    ? item.defaultClipName
                    : (!res->animationClipNames.empty() ? res->animationClipNames.front() : std::string{});
                const u64 cacheKey = (static_cast<u64>(item.skeleton.index) << 32) ^
                                     static_cast<u64>(std::hash<std::string>{}(clipName));
                auto& entry = skinCache[cacheKey];
                if (!entry.valid)
                {
                    for (auto& sm : entry.mats) sm = Mat4::identity();
                    if (const Skeleton* skel = m_assets->getSkeleton(item.skeleton))
                    {
                        const AnimationClip* clip = clipName.empty() ? nullptr
                            : m_assets->getAnimationClip(m_assets->findAnimationClip(clipName));
                        std::vector<BonePose> pose;
                        MotionEvaluator::evaluatePose(*skel, clip, 0.0f, pose);
                        MotionEvaluator::computeSkinningPalette(*skel, pose, entry.mats);
                        entry.valid = true;
                    }
                }
                if (entry.valid) cached = &entry;
            }

            for (const Vertex& v : m->vertices())
            {
                Vec3 p = v.position;
                if (cached)
                {
                    Vec3 sp{ 0.0f, 0.0f, 0.0f };
                    f32 wSum = 0.0f;
                    for (u32 k = 0; k < 4u; ++k)
                    {
                        const f32 w = (&v.boneWeights.x)[k];
                        if (w > 1e-4f && v.boneIndices[k] < kMaxBones)
                        {
                            sp += cached->mats[v.boneIndices[k]].transformPoint(p) * w;
                            wSum += w;
                        }
                    }
                    if (wSum > 1e-4f) p = sp;
                }
                minX = (std::min)(minX, p.x); maxX = (std::max)(maxX, p.x);
                minY = (std::min)(minY, p.y); maxY = (std::max)(maxY, p.y);
                minZ = (std::min)(minZ, p.z); maxZ = (std::max)(maxZ, p.z);
            }
        }
        if (minY > maxY) { minX = -0.5f; maxX = 0.5f; minY = 0.0f; maxY = 1.0f; minZ = -0.5f; maxZ = 0.5f; }

        const f32 maxDim = (std::max)({ maxX - minX, maxY - minY, maxZ - minZ, 1e-4f });
        const f32 autoScale = (maxDim > 6.0f || maxDim < 0.25f) ? (2.0f / maxDim) : 1.0f;
        if (std::abs(autoScale - 1.0f) > 1e-4f)
            ACH_LOG_INFO("Assets", "Auto-scaled imported glTF '{}' by {:.4f} (raw max extent {:.2f}m -> 2.0m).", res->assetName, autoScale, maxDim);

        Vec3 basePos = m_camera.position() + m_camera.forward() * 6.5f;
        const f32 groundY = m_scene->sampleGroundHeight(basePos.x, basePos.z);
        basePos.x -= 0.5f * (minX + maxX) * autoScale;
        basePos.z -= 0.5f * (minZ + maxZ) * autoScale;
        basePos.y  = groundY - minY * autoScale;

        const auto rootEnt = m_scene->createEntity(res->assetName);
        auto& rootTr = m_scene->registry().get<ecs::TransformComponent>(rootEnt);
        rootTr.position = basePos;
        rootTr.scale    = { autoScale, autoScale, autoScale };

        for (const auto& item : res->meshes)
        {
            const auto part = (res->meshes.size() == 1) ? rootEnt : m_scene->createEntity(item.name, rootEnt);
            ecs::MeshRendererComponent mr;
            mr.mesh         = item.mesh;
            mr.material     = item.material;
            mr.meshName     = item.meshName;
            mr.materialName = item.materialName;
            mr.useMeshSubmeshMaterials = true;
            mr.castShadows  = true;
            m_scene->registry().emplace<ecs::MeshRendererComponent>(part, mr);

            if (item.skeleton.isValid())
            {
                ecs::AnimatorComponent anim;
                anim.skeleton     = item.skeleton;
                anim.skeletonName = item.skeletonName;
                anim.activeClipName = !item.defaultClipName.empty()
                    ? item.defaultClipName
                    : (!res->animationClipNames.empty() ? res->animationClipNames.front() : "");
                m_scene->registry().emplace<ecs::AnimatorComponent>(part, anim);
            }
        }
        m_scene->updateAnimations(0.0f, *m_assets, false);
        m_scene->updateWorldTransforms();
        m_selectedEntity = rootEnt;
    }

    void Engine::importTextureFromPath(const std::string& path)
    {
        auto res = m_assets->loadTextureFromFile(path, true);
        if (!res) { ACH_LOG_ERROR("Assets", "{}", res.error()); return; }
        const std::string name = std::filesystem::path(path).stem().string();
        ACH_LOG_INFO("Assets", "Imported texture '{}' into bindless table.", name);

        if (m_selectedEntity.isValid())
        {
            if (auto* mr = m_scene->registry().tryGet<ecs::MeshRendererComponent>(m_selectedEntity))
            {
                if (Material* mat = m_assets->getMaterial(mr->material))
                {
                    mat->albedoTexture = *res;
                    mat->albedoTexName = name;
                }
            }
        }
    }

    void Engine::handleFileDrop(const std::string& path)
    {
        std::string ext = std::filesystem::path(path).extension().string();
        std::transform(ext.begin(), ext.end(), ext.begin(),
            [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

        if (ext == ".glb" || ext == ".gltf")   importGltfFromPath(path);
        else if (ext == ".obj")                importObjFromPath(path);
        else if (ext == ".achscene")           loadSceneFromPath(path);
        else if (ext == ".achmat")
        {
            if (auto mh = m_projectManager.loadMaterialAsset(path, *m_assets); mh && m_selectedEntity.isValid())
            {
                if (auto* mr = m_scene->registry().tryGet<ecs::MeshRendererComponent>(m_selectedEntity))
                {
                    mr->material = *mh;
                    if (const auto* m = m_assets->getMaterial(*mh)) mr->materialName = m->name;
                }
            }
        }
        else if (ext == ".achprefab")
        {
            const Vec3 p = m_camera.position() + m_camera.forward() * 6.0f;
            if (auto spawned = m_projectManager.instantiatePrefab(path, *m_scene, *m_assets, p))
                m_selectedEntity = *spawned;
        }
        else if (ext == ".achs")
        {
            if (m_selectedEntity.isValid() && m_scene->registry().isAlive(m_selectedEntity))
            {
                auto& sc = m_scene->registry().has<ecs::ScriptComponent>(m_selectedEntity)
                    ? m_scene->registry().get<ecs::ScriptComponent>(m_selectedEntity)
                    : m_scene->registry().emplace<ecs::ScriptComponent>(m_selectedEntity);
                sc.scriptPath = m_projectManager.makeProjectRelative(path);
                ensureScriptCompiled(m_selectedEntity, sc, true);
            }
        }
        else if (ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".bmp" || ext == ".tif")
            importTextureFromPath(path);
        else if (ext == ".wav")
        {
            if (m_audio->loadAndPlayWav(path))
                ACH_LOG_INFO("Assets", "Imported and previewed audio '{}'.", std::filesystem::path(path).stem().string());
            else
                ACH_LOG_WARN("Assets", "Failed to import audio file: {}", path);
        }
        else
            ACH_LOG_WARN("Engine", "Unsupported dropped file format: {}", path);
    }

    void Engine::launchProjectileFrom(const Vec3& origin, const Vec3& direction)
    {
        if (m_mode == EngineMode::Edit) enterPlayMode();

        const auto e = m_scene->spawnPrimitive(*m_assets, "Kinetic_Orb", "Sphere", "EmissiveAmber",
            origin, { 0.72f, 0.72f, 0.72f }, ecs::BodyType::Dynamic, 12.0f, ecs::ColliderShape::Sphere);
        auto& rb = m_scene->registry().get<ecs::RigidBodyComponent>(e);
        rb.velocity    = direction.normalized() * 21.0f + Vec3{ 0.0f, 1.4f, 0.0f };
        rb.restitution = 0.6f;
        m_scene->updateWorldTransforms();

        m_audio->playEffect(SoundEffect::ProjectileFire, 0.62f);
    }

    void Engine::launchPhysicsProjectile()
    {
        const Vec3 spawnPos = m_camera.position() + m_camera.forward() * 2.0f;
        launchProjectileFrom(spawnPos, m_camera.forward());
    }

    void Engine::requestScreenshot(const std::string& path)
    {
        m_pendingScreenshotPath = path;
    }

    void Engine::handleShortcuts()
    {
        if (m_editorUI->wantsCaptureKeyboard()) return;
        const bool ctrl = m_input->isKeyDown(VK_CONTROL);
        const bool rmb  = m_input->isMouseDown(MouseButton::Right);

        if (m_input->isKeyPressed(VK_F5))  m_renderer->reloadShaders();
        if (m_input->isKeyPressed(VK_F11) && !m_options.standaloneMode)
            m_editorUI->minimalUiMode = !m_editorUI->minimalUiMode;
        if (m_input->isKeyPressed(VK_F12)) requestScreenshot("acheron_screenshot.bmp");

        if (m_mode != EngineMode::Edit)
        {
            if (m_input->isKeyPressed(VK_F6))
            {
                const i32 curScore = m_scene->directive() ? m_scene->directive()->hudState().score : 0;
                const auto res = SaveGameManager::saveToFile("Content/Saves/quicksave.achsave", *m_scene, curScore);
                if (res)
                {
                    if (m_audio) m_audio->playEffect(SoundEffect::RelicChime, 0.6f, 1.15f);
                    if (auto* dir = m_scene->directive()) dir->postBanner("Quick-Saved Game State (Content/Saves/quicksave.achsave)", 2.8f);
                }
            }
            if (m_input->isKeyPressed(VK_F9))
            {
                i32 loadedScore = 0;
                const auto res = SaveGameManager::loadFromFile("Content/Saves/quicksave.achsave", *m_scene, &loadedScore);
                if (res)
                {
                    if (m_audio) m_audio->playEffect(SoundEffect::RelicChime, 0.6f, 0.92f);
                    if (auto* dir = m_scene->directive()) dir->postBanner("Quick-Loaded Game State!", 2.8f);
                }
                else if (auto* dir = m_scene->directive())
                {
                    dir->postBanner("No Quick-Save Found Yet — Press F6 to Save!", 2.4f);
                }
            }
            if (m_input->isKeyPressed(VK_TAB) && m_possessedAvatar.isValid())
                m_useAvatarCamera = !m_useAvatarCamera;
            if (m_input->isKeyPressed(VK_ESCAPE))
            {
                if (m_options.standaloneMode) requestQuit();
                else stopPlayMode();
            }
            if (!isUsingAvatarCamera() && m_input->isKeyPressed('G'))
                launchPhysicsProjectile();
            return;
        }

        if (ctrl && m_input->isKeyPressed('Z')) undo();
        if (ctrl && m_input->isKeyPressed('Y')) redo();

        // Camera Bookmarks (Ctrl+1..4 save, 1..4 recall)
        for (u32 slot = 0; slot < 4; ++slot)
        {
            const int vk = static_cast<int>('1' + slot);
            if (m_input->isKeyPressed(vk))
            {
                if (ctrl) saveCameraBookmark(slot);
                else if (!rmb) recallCameraBookmark(slot);
            }
        }

        if (!rmb)
        {
            if (m_input->isKeyPressed('W')) m_gizmo.mode = GizmoMode::Translate;
            if (m_input->isKeyPressed('E')) m_gizmo.mode = GizmoMode::Rotate;
            if (m_input->isKeyPressed('R')) m_gizmo.mode = GizmoMode::Scale;
            if (m_input->isKeyPressed('Z') && !ctrl)
                m_renderer->settings().wireframeMode = !m_renderer->settings().wireframeMode;
            if (m_input->isKeyPressed('G')) launchPhysicsProjectile();

            if (m_input->isKeyPressed(VK_END) && m_selectedEntity.isValid())
                snapEntityToGround(m_selectedEntity);

            if (m_input->isKeyPressed('F') && m_selectedEntity.isValid() && m_scene->registry().isAlive(m_selectedEntity))
            {
                if (const auto* tr = m_scene->registry().tryGet<ecs::TransformComponent>(m_selectedEntity))
                    m_camera.focusOn(tr->worldPosition, 6.0f);
            }
            if (ctrl && m_input->isKeyPressed('D') && m_selectedEntity.isValid())
            {
                pushUndoSnapshot();
                m_selectedEntity = m_scene->duplicateEntity(m_selectedEntity);
            }
            if (m_input->isKeyPressed(VK_DELETE) && m_selectedEntity.isValid())
            {
                pushUndoSnapshot();
                m_scene->destroyEntity(m_selectedEntity);
                m_selectedEntity = ecs::kNullEntity;
            }
        }
    }

    void Engine::handleViewportInteraction()
    {
        if (isUsingAvatarCamera()) return;

        const ViewportRect vpRect = m_editorUI->viewportRect();
        const Vec2 rawMouse = m_input->mousePosition();
        const bool inViewport = vpRect.isValid() &&
            rawMouse.x >= vpRect.x && rawMouse.x <= (vpRect.x + vpRect.width) &&
            rawMouse.y >= vpRect.y && rawMouse.y <= (vpRect.y + vpRect.height);

        const bool uiMouse = m_editorUI->wantsCaptureMouse() || !inViewport;
        const bool alt = m_input->isKeyDown(VK_MENU);

        if (!uiMouse)
        {
            m_camera.update(*m_input, m_timer.unscaledDeltaTime(), true);
        }

        const Vec2 localMouse = vpRect.isValid() ? Vec2{ rawMouse.x - vpRect.x, rawMouse.y - vpRect.y } : rawMouse;
        const Extent2u vpExt  = vpRect.isValid()
            ? Extent2u{ static_cast<u32>((std::max)(1.0f, vpRect.width)), static_cast<u32>((std::max)(1.0f, vpRect.height)) }
            : m_window->extent();
        const Ray mouseRay = m_camera.screenPointToRay(localMouse, vpExt);

        // Interactive Landscape Sculptor & Foliage Scatter Viewport Brushes
        if (m_mode == EngineMode::Edit && !uiMouse && !alt && m_scene->landscape().active &&
            (m_toolMode == EditorToolMode::LandscapeSculpt || m_toolMode == EditorToolMode::FoliagePaint))
        {
            Vec3 hitPos{};
            if (m_scene->landscape().raycast(mouseRay, hitPos))
            {
                const Vec3 surfN = m_scene->landscape().sampleNormal(hitPos.x, hitPos.z);
                const f32 r = (m_toolMode == EditorToolMode::LandscapeSculpt) ? m_landscapeBrush.radius : m_foliageBrush.radius;
                const bool eraseFoliage = (m_toolMode == EditorToolMode::FoliagePaint) &&
                                          (m_foliageBrush.eraseMode || m_input->isKeyDown(VK_SHIFT));
                const Vec4 ringCol = (m_toolMode == EditorToolMode::LandscapeSculpt)
                    ? ((m_landscapeBrush.mode == LandscapeBrushMode::RampRoad) ? Vec4{ 0.22f, 0.85f, 1.0f, 0.95f } : Vec4{ 1.0f, 0.62f, 0.14f, 0.95f })
                    : (eraseFoliage ? Vec4{ 0.96f, 0.28f, 0.28f, 0.95f } : Vec4{ 0.20f, 0.92f, 0.48f, 0.95f });
                m_debugRenderer.drawCircle(hitPos + surfN * 0.12f, surfN, r, ringCol, 32);
                m_debugRenderer.drawRay(hitPos, surfN, 1.5f, ringCol);

                if (m_toolMode == EditorToolMode::LandscapeSculpt)
                {
                    if (m_landscapeBrush.mode == LandscapeBrushMode::RampRoad)
                    {
                        if (m_landscapeBrush.rampHasStart)
                        {
                            m_debugRenderer.drawLine(m_landscapeBrush.rampStartPos + Vec3{ 0, 0.25f, 0 },
                                                     hitPos + Vec3{ 0, 0.25f, 0 }, { 0.22f, 0.85f, 1.0f, 1.0f });
                            m_debugRenderer.drawCircle(m_landscapeBrush.rampStartPos + Vec3{ 0, 0.15f, 0 },
                                                       Vec3::unitY(), m_landscapeBrush.radius, { 0.22f, 0.85f, 1.0f, 0.9f }, 24);
                        }
                        if (m_input->isMousePressed(MouseButton::Left))
                        {
                            if (!m_landscapeBrush.rampHasStart)
                            {
                                m_landscapeBrush.rampStartPos = hitPos;
                                m_landscapeBrush.rampHasStart = true;
                                ACH_LOG_INFO("Landscape", "Ramp/Road start set at ({:.1f}, {:.1f}, {:.1f}) — click end point to grade!",
                                    hitPos.x, hitPos.y, hitPos.z);
                            }
                            else
                            {
                                m_scene->landscape().pushUndoSnapshot();
                                if (m_scene->landscape().sculptRamp(m_landscapeBrush.rampStartPos, hitPos, m_landscapeBrush.radius, true))
                                {
                                    rebuildLandscapeGpuMesh();
                                    m_scene->navGrid().bake(*m_scene);
                                    ACH_LOG_INFO("Landscape", "Graded cobblestone Ramp/Road ({:.1f}m width).", m_landscapeBrush.radius * 2.0f);
                                }
                                m_landscapeBrush.rampHasStart = false;
                            }
                        }
                    }
                    else
                    {
                        if (m_input->isMousePressed(MouseButton::Left))
                        {
                            m_scene->landscape().pushUndoSnapshot();
                            if (m_landscapeBrush.mode == LandscapeBrushMode::Flatten)
                                m_landscapeBrush.flattenTargetY = hitPos.y;
                        }
                        if (m_input->isMouseDown(MouseButton::Left))
                        {
                            if (m_scene->landscape().applyBrush(hitPos, m_landscapeBrush, m_timer.unscaledDeltaTime()))
                            {
                                m_landscapeDirty = true;
                            }
                        }
                        if (m_input->isMouseReleased(MouseButton::Left) && m_landscapeDirty)
                        {
                            rebuildLandscapeGpuMesh();
                            m_scene->navGrid().bake(*m_scene);
                        }
                    }
                }
                else if (m_toolMode == EditorToolMode::FoliagePaint && m_input->isMouseDown(MouseButton::Left))
                {
                    if (eraseFoliage)
                    {
                        std::vector<ecs::EntityId> toErase;
                        m_scene->registry().each<ecs::TagComponent, ecs::TransformComponent>(
                            [&](ecs::EntityId e, const ecs::TagComponent& tag, const ecs::TransformComponent& tr) {
                                if (tag.name.find("_Painted") != std::string::npos || tag.tag == "Foliage")
                                {
                                    const Vec3 d = tr.worldPosition - hitPos;
                                    if (d.x * d.x + d.z * d.z <= r * r) toErase.push_back(e);
                                }
                            });
                        if (!toErase.empty())
                        {
                            for (const auto e : toErase)
                            {
                                if (m_selectedEntity == e) m_selectedEntity = ecs::kNullEntity;
                                m_scene->destroyEntity(e);
                            }
                        }
                    }
                    else if ((hitPos - m_lastFoliagePaintPos).length() >= m_foliageBrush.densitySpacing || m_input->isMousePressed(MouseButton::Left))
                    {
                        // Slope filter
                        const f32 slopeDeg = std::acos(std::clamp(surfN.y, 0.0f, 1.0f)) * (180.0f / kPi);
                        if (slopeDeg <= m_foliageBrush.maxSlopeDeg)
                        {
                            std::vector<std::string> species;
                            if (m_foliageBrush.paintOak)     species.push_back("OakTree");
                            if (m_foliageBrush.paintPine)    species.push_back("PineTree");
                            if (m_foliageBrush.paintBoulder) species.push_back("MossyBoulder");
                            if (m_foliageBrush.paintGrass)   species.push_back("GrassTuft");
                            if (m_foliageBrush.paintCrystal) species.push_back("CrystalCluster");
                            if (species.empty())             species.push_back(m_foliageBrush.meshName);

                            m_lastFoliagePaintPos = hitPos;
                            static u32 sPaintSeed = 101;
                            sPaintSeed = sPaintSeed * 1664525u + 1013904223u;
                            const std::string& chosen = species[(sPaintSeed >> 8) % species.size()];
                            const f32 rf  = static_cast<f32>(sPaintSeed & 0xFFFFu) / 65535.0f;
                            const f32 sc  = m_foliageBrush.minScale + (m_foliageBrush.maxScale - m_foliageBrush.minScale) * rf;
                            const f32 yaw = static_cast<f32>((sPaintSeed >> 16) % 360u);
                            const bool isGrass = (chosen == "GrassTuft");
                            const auto spawned = m_scene->spawnWorldProp(*m_assets,
                                chosen + "_Painted", chosen,
                                hitPos - Vec3{ 0, isGrass ? 0.02f : 0.15f, 0 },
                                { sc, sc, sc }, yaw, !isGrass, { 0.45f, 2.0f, 0.45f });
                            if (auto* t = m_scene->registry().tryGet<ecs::TagComponent>(spawned)) t->tag = "Foliage";
                            m_scene->updateWorldTransforms();
                        }
                    }
                }
            }
            if (m_landscapeDirty)
            {
                m_landscapeRebuildCooldown -= m_timer.unscaledDeltaTime();
                if (m_landscapeRebuildCooldown <= 0.0f)
                {
                    rebuildLandscapeGpuMesh();
                    m_landscapeRebuildCooldown = 0.075f;
                }
            }
            return;
        }

        bool gizmoConsumed = false;
        if (m_mode == EngineMode::Edit && m_selectedEntity.isValid() && m_scene->registry().isAlive(m_selectedEntity) && !uiMouse && !alt)
        {
            if (auto* tr = m_scene->registry().tryGet<ecs::TransformComponent>(m_selectedEntity))
            {
                const bool wasDragging = m_gizmo.isDragging();
                gizmoConsumed = m_gizmo.update(*tr, mouseRay, m_camera.position(),
                    m_input->isMouseDown(MouseButton::Left),
                    m_input->isMousePressed(MouseButton::Left),
                    m_input->isMouseReleased(MouseButton::Left),
                    m_gizmo.snapToGrid || m_input->isKeyDown(VK_CONTROL));

                if (!wasDragging && m_gizmo.isDragging()) pushUndoSnapshot();
                if (gizmoConsumed)
                {
                    m_scene->updateWorldTransforms();
                    if (auto* rb = m_scene->registry().tryGet<ecs::RigidBodyComponent>(m_selectedEntity))
                    {
                        rb->velocity = Vec3::zero(); rb->angularVelocity = Vec3::zero(); rb->wake();
                    }
                }
            }
        }

        if (!uiMouse && !gizmoConsumed && !alt && m_input->isMousePressed(MouseButton::Left))
        {
            const auto hit = PhysicsWorld::raycast(*m_scene, *m_assets, mouseRay);
            m_selectedEntity = hit.hit ? hit.entity : ecs::kNullEntity;
        }
    }

    int Engine::run()
    {
        u32 renderedFrames = 0;

        while (!m_quitRequested && m_window->pollEvents())
        {
            Profiler::instance().beginFrame();
            m_timer.tick();
            m_input->update(m_window->isFocused());

            if (m_window->isMinimized())
            {
                Sleep(16);
                continue;
            }

            m_debugRenderer.clear();

            // Build native DirectX 12 Studio UI layout first so ViewportRect & UI capture are exact for this frame
            const auto scExt = m_swapChain->extent();
            m_editorUI->beginFrame(scExt.width, scExt.height,
                m_timer.unscaledDeltaTime(), static_cast<f32>(m_timer.elapsedSeconds()));
            m_editorUI->buildLayout(*this);
            m_editorUI->endFrame();

            handleShortcuts();
            handleViewportInteraction();

            const bool runSim = (m_mode == EngineMode::Play) || m_stepRequested;
            if (runSim)
            {
                const f32 simDt = m_stepRequested ? (1.0f / 60.0f) : m_timer.deltaTime();
                m_stepRequested = false;
                m_simElapsedTime += simDt;

                auto ctx = buildGameplayContext();
                if (auto* dir = m_scene->directive()) dir->onRealmTick(ctx, simDt);

                // Tick all active user-derived C++ Vessel / Avatar classes
                std::vector<ecs::EntityId> vesselEntities;
                m_scene->registry().each<ecs::VesselComponent>([&](ecs::EntityId e, ecs::VesselComponent&) {
                    vesselEntities.push_back(e);
                });
                for (const auto e : vesselEntities)
                {
                    if (!m_scene->registry().isAlive(e)) continue;
                    const auto* tag = m_scene->registry().tryGet<ecs::TagComponent>(e);
                    if (tag && !tag->active) continue;
                    auto* vc = m_scene->registry().tryGet<ecs::VesselComponent>(e);
                    if (!vc || !vc->instance || !vc->instance->tickEnabled) continue;
                    if (!vc->spawned) { vc->instance->onSpawn(ctx); vc->spawned = true; }
                    vc->instance->onTick(ctx, simDt);
                }

                // Tick all Conduit Visual Scripting Graphs
                std::vector<ecs::EntityId> conduitEntities;
                m_scene->registry().each<ecs::ConduitComponent>([&](ecs::EntityId e, ecs::ConduitComponent&) {
                    conduitEntities.push_back(e);
                });
                for (const auto e : conduitEntities)
                {
                    if (!m_scene->registry().isAlive(e)) continue;
                    const auto* tag = m_scene->registry().tryGet<ecs::TagComponent>(e);
                    if (tag && !tag->active) continue;
                    if (auto* cc = m_scene->registry().tryGet<ecs::ConduitComponent>(e))
                        cc->graph.tick(e, ctx, simDt);
                }

                // Tick Hot-Reloadable AcheronScript (.achs) Components!
                updateScripts(simDt, true);

                // Tick Autonomous AI Navigation Agents, Triggers/Interactables & Multi-Genre Systems (Skill-Checks, Terror, Flashlight, Storm)!
                m_scene->updateNavAgents(simDt, &ctx);
                m_scene->updateTriggersAndInteractables(ctx, simDt);
                m_scene->updateMultiGenreSystems(ctx, simDt);

                m_scene->updateBehaviors(simDt, m_simElapsedTime, *m_assets);
                m_scene->updateAnimations(simDt, *m_assets, true);
                m_scene->updateWorldTransforms();
                m_scene->updateWindImpulses(simDt);
                m_scene->updateEnvironment(simDt);
                WaterSystem::updateBuoyancy(*m_scene, simDt, m_simElapsedTime);
                m_physics->step(*m_scene, simDt);
                EmberVFXSystem::update(*m_scene, simDt, m_simElapsedTime);
            }
            else
            {
                const f32 editDt = m_timer.unscaledDeltaTime();
                updateScripts(editDt, false); // Poll disk timestamps for instant edit-mode hot-reload
                m_scene->updateWindImpulses(editDt);
                m_scene->updateEnvironment(editDt);
                m_scene->updateAnimations(editDt, *m_assets, false);
                m_scene->updateWorldTransforms();
                EmberVFXSystem::update(*m_scene, editDt, static_cast<f32>(m_timer.elapsedSeconds()));
            }

            // Tick Real WinSock2 UDP Networking & Entity Snapshot Replication!
            m_network.tick(*m_scene, m_timer.unscaledDeltaTime());

            const ViewportRect vpRect = m_editorUI->viewportRect();
            const Extent2u renderVpExt = vpRect.isValid()
                ? Extent2u{ static_cast<u32>((std::max)(1.0f, vpRect.width)), static_cast<u32>((std::max)(1.0f, vpRect.height)) }
                : scExt;

            RenderCameraData camData = m_camera.buildCameraData(renderVpExt);
            if (isUsingAvatarCamera() && m_scene->registry().isAlive(m_possessedAvatar))
            {
                if (auto* vc = m_scene->registry().tryGet<ecs::VesselComponent>(m_possessedAvatar); vc && vc->instance)
                {
                    if (auto* avatar = dynamic_cast<Avatar*>(vc->instance.get()))
                    {
                        camData = avatar->computeCameraData(*m_scene, renderVpExt, m_assets.get());
                        // Dynamic film autofocus: track aim target when aiming, or lock razor-sharp onto the Hero when exploring!
                        if (m_renderer->settings().bokehDofEnabled)
                        {
                            f32 targetDist = 6.8f;
                            if (avatar->isAiming())
                            {
                                const auto aimHit = PhysicsWorld::raycast(*m_scene, *m_assets, Ray{ camData.position, camData.forward }, m_possessedAvatar);
                                targetDist = aimHit.hit ? std::clamp(aimHit.distance, 1.5f, 45.0f) : 12.0f;
                            }
                            else if (const auto* atr = m_scene->registry().tryGet<ecs::TransformComponent>(m_possessedAvatar))
                            {
                                targetDist = std::clamp(((atr->worldPosition + Vec3{ 0.0f, 1.25f, 0.0f }) - camData.position).length(), 1.5f, 24.0f);
                            }
                            auto& fd = m_renderer->settings().bokehFocusDistance;
                            fd += (targetDist - fd) * std::clamp(m_timer.unscaledDeltaTime() * 14.0f, 0.0f, 1.0f);
                        }
                    }
                }
            }

            // Honor Cinematic Camera Track Preview from Multi-Track Sequencer!
            m_scene->registry().each<ecs::TransformComponent, ecs::MotionTrackComponent>(
                [&](ecs::EntityId, const ecs::TransformComponent& tr, const ecs::MotionTrackComponent& mt) {
                    if (mt.animateCamera && mt.previewCamera)
                    {
                        const f32 aspect = static_cast<f32>(renderVpExt.width) / static_cast<f32>((std::max)(1u, renderVpExt.height));
                        const Vec3 eye = tr.worldPosition;
                        const Vec3 fwd = tr.forward();
                        const Vec3 up  = tr.up();
                        camData.position = eye;
                        camData.forward  = fwd;
                        camData.view     = Mat4::lookAtLH(eye, eye + fwd, up);
                        camData.proj     = Mat4::perspectiveLH(mt.sampledCameraFov * kDegToRad, aspect, 0.1f, 500.0f);
                    }
                });

            // Update Open-World Streaming Partition & Distance LOD around active camera!
            m_worldPartition.update(*m_scene, camData.position);

            // Sync 3D Spatial Audio Listener with active camera basis every frame!
            if (m_audio)
            {
                Vec3 camRight = Vec3::cross(Vec3::unitY(), camData.forward);
                camRight = (camRight.lengthSq() > 1e-6f) ? camRight.normalized() : Vec3::unitX();
                m_audio->updateListener(camData.position, camData.forward, camRight);
            }

            if (m_mode == EngineMode::Edit && m_selectedEntity.isValid() && m_scene->registry().isAlive(m_selectedEntity))
            {
                if (const auto* tr = m_scene->registry().tryGet<ecs::TransformComponent>(m_selectedEntity))
                {
                    m_gizmo.draw(m_debugRenderer, *tr, camData.position);
                }
            }

            std::string shotPath = std::move(m_pendingScreenshotPath);
            if (m_options.smokeTestFrames > 0 && renderedFrames + 1 == m_options.smokeTestFrames &&
                !m_options.screenshotPath.empty())
            {
                shotPath = m_options.screenshotPath;
            }

            m_renderer->renderFrame(
                *m_scene,
                *m_assets,
                camData,
                static_cast<f32>(m_timer.elapsedSeconds()),
                (m_mode == EngineMode::Edit) ? m_selectedEntity : ecs::kNullEntity,
                m_debugRenderer,
                [this](ID3D12GraphicsCommandList* cmd, u32 frameSlot) { m_editorUI->render(cmd, frameSlot); },
                shotPath,
                vpRect);

            m_swapChain->present();
            m_device->pollDebugMessages();
            Profiler::instance().endFrame();

            ++renderedFrames;
            if (m_options.smokeTestFrames > 0 && renderedFrames >= m_options.smokeTestFrames)
            {
                ACH_LOG_INFO("SmokeTest", "Completed {} GPU frames cleanly (D3D12 validation errors: {}).",
                    renderedFrames, m_device->totalValidationErrors());
                break;
            }
        }

        m_device->waitForGpuIdle();
        m_device->pollDebugMessages();
        return (m_device->totalValidationErrors() == 0) ? 0 : 2;
    }
}
