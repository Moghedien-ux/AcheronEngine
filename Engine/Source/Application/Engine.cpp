#include <Acheron/Application/Engine.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Core/Profiler.h>
#include <Acheron/Scene/SceneSerializer.h>
#include <Acheron/VFX/EmberVFX.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>

namespace acheron
{
    Engine::Engine(const EngineLaunchOptions& options)
        : m_options(options)
    {
        ACH_LOG_INFO("Engine", "Booting Acheron Engine 4.0 (DirectX 12 / C++23 / SM 6.0)...");

        WindowDesc wDesc{};
        wDesc.width  = options.width;
        wDesc.height = options.height;
        wDesc.title  = L"Acheron Studio 4.0 — DirectX 12 Engine";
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
        m_swapChain = std::make_unique<rhi::D3D12SwapChain>(*m_device, m_window->handle(), ext.width, ext.height, options.vsync);

        m_assets   = std::make_unique<AssetManager>(*m_device);
        m_assets->initializeBuiltins();

        m_scene    = std::make_unique<Scene>("Citadel Highland Valley");
        m_physics  = std::make_unique<PhysicsWorld>(m_eventBus);
        m_renderer = std::make_unique<SceneRenderer>(*m_device, *m_swapChain);
        m_editorUI = std::make_unique<EditorUI>(*m_device, m_window->handle());
        m_editorUI->setInitialBottomTab(options.initialBottomTab);

        // Pre-compile default Prism Node Shader Graph presets directly via live DXC SM 6.0!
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

        loadPreset(options.initialPreset);
        if (options.startInPlayMode)
        {
            enterPlayMode();
        }

        ACH_LOG_INFO("Engine", "Acheron Studio ready ({} registered C++ gameplay classes).",
            ClassRegistry::instance().listAll().size());
    }

    Engine::~Engine()
    {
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

    void Engine::loadPreset(ScenePreset preset)
    {
        if (m_mode != EngineMode::Edit) stopPlayMode();
        m_scene->loadPreset(preset, *m_assets);
        m_selectedEntity  = ecs::kNullEntity;
        m_possessedAvatar = ecs::kNullEntity;

        for (const auto e : m_scene->registry().entities())
        {
            const auto* tag = m_scene->registry().tryGet<ecs::TagComponent>(e);
            if (tag && (tag->name == "Player_Sentinel" || tag->name == "WreckingSphere" ||
                        tag->name == "Explorer_Sentinel" || tag->name == "Star_Helios"))
            {
                m_selectedEntity = e;
                break;
            }
        }
        m_undoStack.clear();
        m_redoStack.clear();
        m_camera.reset();

        if (preset == ScenePreset::PbrShowcase)
            m_camera.lookAt({ -2.2f, 3.3f, -11.4f }, { 0.4f, 1.8f, 3.2f });
        else if (preset == ScenePreset::OutdoorTerrain)
            m_camera.lookAt({ -4.5f, 6.2f, -15.0f }, { 0.0f, 1.8f, 3.0f });
        else if (preset == ScenePreset::SolarOrrery)
            m_camera.lookAt({ 0.0f, 4.4f, -12.5f }, { 0.0f, 1.4f, 2.0f });
        else if (preset == ScenePreset::ArenaRelicTrial)
            m_camera.lookAt({ 0.0f, 5.2f, -14.5f }, { 0.0f, 1.5f, 1.5f });

        // Warm up Ember fire & dust motes for 1.5s so flames look blazing immediately on frame 1!
        for (int i = 0; i < 45; ++i) EmberVFXSystem::update(*m_scene, 0.033f, static_cast<f32>(i) * 0.033f);
    }

    void Engine::rebuildLandscapeGpuMesh()
    {
        if (!m_scene->landscape().active) return;
        m_renderer->commandContext().waitForAllFrames();
        m_device->waitForGpuIdle();
        m_scene->landscape().rebuildAndUpload(*m_assets, "CitadelLandscape");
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

        // Locate or spawn playable Avatar if Directive enables possession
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
        else m_selectedEntity = ecs::kNullEntity;
    }

    void Engine::importObjFromPath(const std::string& path)
    {
        auto res = m_assets->loadObjMesh(path);
        if (!res)
        {
            ACH_LOG_ERROR("Assets", "{}", res.error());
            return;
        }
        const Mesh* mesh = m_assets->getMesh(*res);
        pushUndoSnapshot();
        const Vec3 p = m_camera.position() + m_camera.forward() * 6.0f;
        const auto e = m_scene->spawnPrimitive(*m_assets, mesh->name(), mesh->name(), "BrushedSteel", p);
        m_scene->updateWorldTransforms();
        m_selectedEntity = e;
    }

    void Engine::importGltfFromPath(const std::string& path)
    {
        auto res = m_assets->loadGltfAsset(path);
        if (!res)
        {
            ACH_LOG_ERROR("Assets", "{}", res.error());
            return;
        }
        pushUndoSnapshot();
        const Vec3 basePos = m_camera.position() + m_camera.forward() * 6.5f;
        const auto rootEnt = m_scene->createEntity(res->assetName);
        m_scene->registry().get<ecs::TransformComponent>(rootEnt).position = basePos;

        for (const auto& item : res->meshes)
        {
            const auto part = (res->meshes.size() == 1) ? rootEnt : m_scene->createEntity(item.name, rootEnt);
            ecs::MeshRendererComponent mr;
            mr.mesh         = item.mesh;
            mr.material     = item.material;
            mr.meshName     = item.meshName;
            mr.materialName = item.materialName;
            mr.useMeshSubmeshMaterials = true;
            m_scene->registry().emplace<ecs::MeshRendererComponent>(part, mr);

            if (item.skeleton.isValid())
            {
                ecs::AnimatorComponent anim;
                anim.skeleton     = item.skeleton;
                anim.skeletonName = item.skeletonName;
                if (!res->animationClipNames.empty()) anim.activeClipName = res->animationClipNames.front();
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
        if (!res)
        {
            ACH_LOG_ERROR("Assets", "{}", res.error());
            return;
        }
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

        if (ext == ".glb" || ext == ".gltf") importGltfFromPath(path);
        else if (ext == ".obj")              importObjFromPath(path);
        else if (ext == ".achscene")         loadSceneFromPath(path);
        else if (ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".bmp" || ext == ".tif")
            importTextureFromPath(path);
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
        if (m_input->isKeyPressed(VK_F11)) m_editorUI->minimalUiMode = !m_editorUI->minimalUiMode;
        if (m_input->isKeyPressed(VK_F12)) requestScreenshot("acheron_screenshot.bmp");

        if (m_mode != EngineMode::Edit)
        {
            if (m_input->isKeyPressed(VK_TAB) && m_possessedAvatar.isValid())
                m_useAvatarCamera = !m_useAvatarCamera;
            if (m_input->isKeyPressed(VK_ESCAPE))
                stopPlayMode();
            if (!isUsingAvatarCamera() && m_input->isKeyPressed('G'))
                launchPhysicsProjectile();
            return;
        }

        if (ctrl && m_input->isKeyPressed('Z')) undo();
        if (ctrl && m_input->isKeyPressed('Y')) redo();

        if (!rmb)
        {
            if (m_input->isKeyPressed('W')) m_gizmo.mode = GizmoMode::Translate;
            if (m_input->isKeyPressed('E')) m_gizmo.mode = GizmoMode::Rotate;
            if (m_input->isKeyPressed('R')) m_gizmo.mode = GizmoMode::Scale;
            if (m_input->isKeyPressed('Z') && !ctrl)
                m_renderer->settings().wireframeMode = !m_renderer->settings().wireframeMode;
            if (m_input->isKeyPressed('G')) launchPhysicsProjectile();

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

        const bool uiMouse = m_editorUI->wantsCaptureMouse();
        const bool alt = m_input->isKeyDown(VK_MENU);

        if (!uiMouse)
        {
            m_camera.update(*m_input, m_timer.unscaledDeltaTime(), true);
        }

        const Extent2u vp = m_window->extent();
        const Ray mouseRay = m_camera.screenPointToRay(m_input->mousePosition(), vp);

        // Interactive Landscape Sculptor & Foliage Scatter Viewport Brushes!
        if (m_mode == EngineMode::Edit && !uiMouse && !alt && m_scene->landscape().active &&
            (m_toolMode == EditorToolMode::LandscapeSculpt || m_toolMode == EditorToolMode::FoliagePaint))
        {
            Vec3 hitPos{};
            if (m_scene->landscape().raycast(mouseRay, hitPos))
            {
                const Vec3 surfN = m_scene->landscape().sampleNormal(hitPos.x, hitPos.z);
                const f32 r = (m_toolMode == EditorToolMode::LandscapeSculpt) ? m_landscapeBrush.radius : m_foliageBrush.radius;
                const Vec4 ringCol = (m_toolMode == EditorToolMode::LandscapeSculpt)
                    ? Vec4{ 1.0f, 0.62f, 0.14f, 0.95f } : Vec4{ 0.20f, 0.92f, 0.48f, 0.95f };
                m_debugRenderer.drawCircle(hitPos + surfN * 0.12f, surfN, r, ringCol, 32);
                m_debugRenderer.drawRay(hitPos, surfN, 1.5f, ringCol);

                if (m_toolMode == EditorToolMode::LandscapeSculpt)
                {
                    if (m_input->isMousePressed(MouseButton::Left) && m_landscapeBrush.mode == LandscapeBrushMode::Flatten)
                    {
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
                else if (m_toolMode == EditorToolMode::FoliagePaint && m_input->isMouseDown(MouseButton::Left))
                {
                    if ((hitPos - m_lastFoliagePaintPos).length() >= m_foliageBrush.densitySpacing || m_input->isMousePressed(MouseButton::Left))
                    {
                        m_lastFoliagePaintPos = hitPos;
                        static u32 sPaintSeed = 101;
                        sPaintSeed = sPaintSeed * 1664525u + 1013904223u;
                        const f32 rf = static_cast<f32>(sPaintSeed & 0xFFFFu) / 65535.0f;
                        const f32 sc = m_foliageBrush.minScale + (m_foliageBrush.maxScale - m_foliageBrush.minScale) * rf;
                        const f32 yaw = static_cast<f32>((sPaintSeed >> 16) % 360u);
                        const bool isGrass = (m_foliageBrush.meshName == "GrassTuft");
                        m_scene->spawnWorldProp(*m_assets,
                            m_foliageBrush.meshName + "_Painted",
                            m_foliageBrush.meshName,
                            hitPos - Vec3{ 0, isGrass ? 0.02f : 0.15f, 0 },
                            { sc, sc, sc }, yaw, !isGrass, { 0.45f, 2.0f, 0.45f });
                        m_scene->updateWorldTransforms();
                    }
                }
            }
            if (m_landscapeDirty)
            {
                m_landscapeRebuildCooldown -= m_timer.unscaledDeltaTime();
                if (m_landscapeRebuildCooldown <= 0.0f)
                {
                    rebuildLandscapeGpuMesh();
                    m_landscapeRebuildCooldown = 0.075f; // Smooth ~13 Hz live GPU terrain sculpting!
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
                    m_input->isKeyDown(VK_CONTROL));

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

                // Tick all Conduit Visual Scripting Graphs!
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

                // Tick Autonomous AI Navigation Agents (A* Pathfinding)
                m_scene->updateNavAgents(simDt);

                m_scene->updateBehaviors(simDt, m_simElapsedTime, *m_assets);
                m_scene->updateAnimations(simDt, *m_assets, true);
                m_scene->updateWorldTransforms();
                m_physics->step(*m_scene, simDt);
                EmberVFXSystem::update(*m_scene, simDt, m_simElapsedTime);
            }
            else
            {
                // Keep skeletal animations & Ember fire/motes alive in Edit Mode!
                const f32 editDt = m_timer.unscaledDeltaTime();
                m_scene->updateAnimations(editDt, *m_assets, false);
                m_scene->updateWorldTransforms();
                EmberVFXSystem::update(*m_scene, editDt, static_cast<f32>(m_timer.elapsedSeconds()));
            }

            // Determine Active Render Camera (Possessed Playable Avatar vs Studio FreeCam)
            RenderCameraData camData = m_camera.buildCameraData(m_swapChain->extent());
            if (isUsingAvatarCamera() && m_scene->registry().isAlive(m_possessedAvatar))
            {
                if (auto* vc = m_scene->registry().tryGet<ecs::VesselComponent>(m_possessedAvatar); vc && vc->instance)
                {
                    if (auto* avatar = dynamic_cast<Avatar*>(vc->instance.get()))
                    {
                        camData = avatar->computeCameraData(*m_scene, m_swapChain->extent());
                    }
                }
            }

            // Draw 3D Transform Gizmo in Edit Mode
            if (m_mode == EngineMode::Edit && m_selectedEntity.isValid() && m_scene->registry().isAlive(m_selectedEntity))
            {
                if (const auto* tr = m_scene->registry().tryGet<ecs::TransformComponent>(m_selectedEntity))
                {
                    m_gizmo.draw(m_debugRenderer, *tr, camData.position);
                }
            }

            m_editorUI->beginFrame();
            m_editorUI->buildLayout(*this);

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
                [this](ID3D12GraphicsCommandList* cmd) { m_editorUI->render(cmd); },
                shotPath);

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
