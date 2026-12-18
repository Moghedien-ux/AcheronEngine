#pragma once

#include <Acheron/Assets/AssetManager.h>
#include <Acheron/Audio/AudioEngine.h>
#include <Acheron/Core/EventBus.h>
#include <Acheron/Core/JobSystem.h>
#include <Acheron/Core/Timer.h>
#include <Acheron/Core/Types.h>
#include <Acheron/Editor/EditorCamera.h>
#include <Acheron/Editor/EditorUI.h>
#include <Acheron/Editor/Gizmo.h>
#include <Acheron/Gameplay/GameplayFramework.h>
#include <Acheron/Network/NetworkManager.h>
#include <Acheron/Physics/PhysicsWorld.h>
#include <Acheron/Platform/Input.h>
#include <Acheron/Platform/Window.h>
#include <Acheron/Project/ProjectManager.h>
#include <Acheron/RHI/D3D12Device.h>
#include <Acheron/RHI/D3D12SwapChain.h>
#include <Acheron/Renderer/DebugRenderer.h>
#include <Acheron/Renderer/SceneRenderer.h>
#include <Acheron/Scene/Scene.h>
#include <Acheron/Shaders/PrismGraph.h>
#include <Acheron/World/Landscape.h>
#include <Acheron/World/WorldPartition.h>
#include <array>
#include <atomic>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace acheron
{
    enum class EngineMode : u8
    {
        Edit = 0,
        Play,
        Paused
    };

    enum class EditorToolMode : u8
    {
        Select = 0,
        LandscapeSculpt,
        FoliagePaint
    };

    struct FoliageBrushSettings
    {
        std::string meshName{ "OakTree" };
        bool paintOak{ true };
        bool paintPine{ true };
        bool paintBoulder{ false };
        bool paintGrass{ false };
        bool paintCrystal{ false };
        bool eraseMode{ false };
        f32 radius{ 3.5f };
        f32 minScale{ 0.85f };
        f32 maxScale{ 1.35f };
        f32 densitySpacing{ 2.8f };
        f32 maxSlopeDeg{ 38.0f };
    };

    struct CameraBookmark
    {
        bool valid{ false };
        Vec3 eye{ 0.0f };
        Vec3 target{ 0.0f };
    };

    struct EngineLaunchOptions
    {
        u32 width{ 1600 };
        u32 height{ 920 };
        bool enableD3DDebug{ false };
        bool enableGpuValidation{ false };
        bool vsync{ true };
        ScenePreset initialPreset{ ScenePreset::PbrShowcase };
        u32 smokeTestFrames{ 0 };
        std::string screenshotPath;
        bool startInPlayMode{ false };
        bool standaloneMode{ false };
        std::string initialScenePath;
        i32 initialBottomTab{ 0 };
        i32 initialDebugView{ 0 };
        bool enableBokehDof{ false };
        bool enableHdr10{ false };
        f32 renderScale{ 1.0f };
        f32 initialTimeOfDay{ -1.0f };
        HICON hIcon{ nullptr };
    };

    class Engine final : NonCopyable
    {
    public:
        explicit Engine(const EngineLaunchOptions& options);
        ~Engine();

        int run();

        // Editor & Gameplay Actions
        void enterPlayMode();
        void togglePauseMode();
        void stepSingleFrame();
        void stopPlayMode();

        void loadPreset(ScenePreset preset);
        void createNewEmptyScene();
        void saveSceneToPath(const std::string& path);
        void loadSceneFromPath(const std::string& path);
        void importObjFromPath(const std::string& path);
        void importGltfFromPath(const std::string& path);
        void importTextureFromPath(const std::string& path);
        void launchPhysicsProjectile();
        void launchProjectileFrom(const Vec3& origin, const Vec3& direction);
        void requestScreenshot(const std::string& path);

        // Acheron 5.0 Production Workflow: Hot-Reload Scripts, Snap-to-Ground, Bookmarks, Async C++ Builder
        void reloadScriptFile(const std::string& scriptPath);
        void snapEntityToGround(ecs::EntityId entity);
        void saveCameraBookmark(u32 slot);
        void recallCameraBookmark(u32 slot);
        [[nodiscard]] const CameraBookmark& cameraBookmark(u32 slot) const noexcept { return m_bookmarks[slot % 4]; }

        void triggerCppRebuildAsync();
        [[nodiscard]] bool isCppBuildRunning() const noexcept { return m_cppBuildRunning.load(); }
        [[nodiscard]] std::string cppBuildStatus() const;

        // Undo / Redo
        void pushUndoSnapshot();
        void undo();
        void redo();
        [[nodiscard]] bool canUndo() const noexcept { return !m_undoStack.empty(); }
        [[nodiscard]] bool canRedo() const noexcept { return !m_redoStack.empty(); }

        // Accessors
        [[nodiscard]] EngineMode mode() const noexcept { return m_mode; }
        [[nodiscard]] bool isStandaloneMode() const noexcept { return m_options.standaloneMode; }
        [[nodiscard]] Scene& scene() noexcept { return *m_scene; }
        [[nodiscard]] AssetManager& assets() noexcept { return *m_assets; }
        [[nodiscard]] ProjectManager& projectManager() noexcept { return m_projectManager; }
        [[nodiscard]] SceneRenderer& renderer() noexcept { return *m_renderer; }
        [[nodiscard]] PhysicsWorld& physics() noexcept { return *m_physics; }
        [[nodiscard]] AudioEngine& audio() noexcept { return *m_audio; }
        [[nodiscard]] rhi::D3D12Device& device() noexcept { return *m_device; }
        [[nodiscard]] rhi::D3D12SwapChain& swapChain() noexcept { return *m_swapChain; }
        [[nodiscard]] Window& window() noexcept { return *m_window; }
        [[nodiscard]] Timer& timer() noexcept { return m_timer; }
        [[nodiscard]] EditorCamera& camera() noexcept { return m_camera; }
        [[nodiscard]] TransformGizmo& gizmo() noexcept { return m_gizmo; }
        [[nodiscard]] JobSystem& jobs() noexcept { return m_jobSystem; }
        [[nodiscard]] WorldPartitionSystem& worldPartition() noexcept { return m_worldPartition; }
        [[nodiscard]] NetworkManager& network() noexcept { return m_network; }

        [[nodiscard]] ecs::EntityId selectedEntity() const noexcept { return m_selectedEntity; }
        void setSelectedEntity(ecs::EntityId id) noexcept { m_selectedEntity = id; }
        [[nodiscard]] ecs::EntityId possessedAvatar() const noexcept { return m_possessedAvatar; }
        [[nodiscard]] bool isUsingAvatarCamera() const noexcept { return m_mode != EngineMode::Edit && m_useAvatarCamera && m_possessedAvatar.isValid(); }
        void toggleAvatarCamera() noexcept { m_useAvatarCamera = !m_useAvatarCamera; }
        void requestQuit() noexcept { m_quitRequested = true; }

        // Studio Tools (Landscape Sculptor, Foliage Brush, Prism Shader Graph)
        [[nodiscard]] EditorToolMode toolMode() const noexcept { return m_toolMode; }
        void setToolMode(EditorToolMode m) noexcept { m_toolMode = m; }
        [[nodiscard]] LandscapeBrushSettings& landscapeBrush() noexcept { return m_landscapeBrush; }
        [[nodiscard]] FoliageBrushSettings& foliageBrush() noexcept { return m_foliageBrush; }
        [[nodiscard]] PrismGraph& prismGraph() noexcept { return m_prismGraph; }
        void rebuildLandscapeGpuMesh();

    private:
        GameplayContext buildGameplayContext();
        ScriptHostContext buildScriptHostContext(ecs::EntityId self, f32 dt);
        void ensureScriptCompiled(ecs::EntityId entity, ecs::ScriptComponent& sc, bool forceReload = false);
        void updateScripts(f32 dt, bool runUpdate);
        void handleShortcuts();
        void handleViewportInteraction();
        void handleFileDrop(const std::string& path);

        EngineLaunchOptions m_options;
        EventBus m_eventBus;
        JobSystem m_jobSystem;
        Timer m_timer;
        ProjectManager m_projectManager;

        std::unique_ptr<Window> m_window;
        std::unique_ptr<Input> m_input;
        std::unique_ptr<AudioEngine> m_audio;
        std::unique_ptr<rhi::D3D12Device> m_device;
        std::unique_ptr<rhi::D3D12SwapChain> m_swapChain;
        std::unique_ptr<AssetManager> m_assets;
        std::unique_ptr<Scene> m_scene;
        std::unique_ptr<PhysicsWorld> m_physics;
        std::unique_ptr<SceneRenderer> m_renderer;
        std::unique_ptr<EditorUI> m_editorUI;

        DebugRenderer m_debugRenderer;
        EditorCamera m_camera;
        TransformGizmo m_gizmo;
        WorldPartitionSystem m_worldPartition;
        NetworkManager m_network;
        std::array<CameraBookmark, 4> m_bookmarks{};

        ecs::EntityId m_selectedEntity{ ecs::kNullEntity };
        ecs::EntityId m_possessedAvatar{ ecs::kNullEntity };
        bool m_useAvatarCamera{ true };

        EngineMode m_mode{ EngineMode::Edit };
        std::string m_playModeSnapshot;
        bool m_stepRequested{ false };
        bool m_quitRequested{ false };
        f32 m_simElapsedTime{ 0.0f };
        f32 m_scriptHotReloadTimer{ 0.0f };
        std::string m_pendingScreenshotPath;

        static constexpr usize kMaxUndoDepth = 32;
        std::deque<std::string> m_undoStack;
        std::deque<std::string> m_redoStack;

        EditorToolMode m_toolMode{ EditorToolMode::Select };
        LandscapeBrushSettings m_landscapeBrush{};
        FoliageBrushSettings m_foliageBrush{};
        Vec3 m_lastFoliagePaintPos{ 1e6f, 0.0f, 1e6f };
        f32 m_landscapeRebuildCooldown{ 0.0f };
        bool m_landscapeDirty{ false };
        PrismGraph m_prismGraph;

        // Async Live C++ Project Builder state
        std::atomic<bool> m_cppBuildRunning{ false };
        mutable std::mutex m_cppBuildMutex;
        std::string m_cppBuildStatus{ "Idle" };
        std::thread m_cppBuildThread;
    };
}
