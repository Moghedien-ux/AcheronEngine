#pragma once

#include <Acheron/Assets/AssetManager.h>
#include <Acheron/Core/Types.h>
#include <Acheron/ECS/Entity.h>
#include <Acheron/Gameplay/GameplayFramework.h>
#include <Acheron/Project/ProjectManager.h>
#include <Acheron/RHI/D3D12Device.h>
#include <Acheron/Renderer/RenderCamera.h>
#include <Acheron/UI/AcheronUI.h>
#include <Windows.h>
#include <array>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace acheron
{
    class Engine;

    class EditorUI final : NonCopyable
    {
    public:
        EditorUI(rhi::D3D12Device& device, HWND hwnd,
                 DXGI_FORMAT backBufferFormat = DXGI_FORMAT_R8G8B8A8_UNORM);
        ~EditorUI();

        bool handleWin32Message(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

        void beginFrame(u32 screenW, u32 screenH, f32 dt, f32 elapsedTime);
        void buildLayout(Engine& engine);
        void endFrame();
        void render(ID3D12GraphicsCommandList* cmdList, u32 frameSlot);

        [[nodiscard]] bool wantsCaptureMouse() const noexcept;
        [[nodiscard]] bool wantsCaptureKeyboard() const noexcept;
        [[nodiscard]] ViewportRect viewportRect() const noexcept { return m_viewportRect; }

        void setInitialBottomTab(i32 tabIdx) noexcept { m_requestedBottomTab = tabIdx; }
        void openScriptInStudio(Engine& engine, const std::string& scriptPath);

        bool showHierarchy{ true };
        bool showInspector{ true };
        bool showBottomDock{ true };
        bool showViewportHud{ true };
        bool showControlsPopup{ false };
        bool minimalUiMode{ false };

    private:
        // Chrome & Core Panels (EditorUI.cpp)
        void drawMenuBar(Engine& engine, ui::Rect r);
        void drawToolbar(Engine& engine, ui::Rect r);
        void drawHierarchyPanel(Engine& engine, ui::Rect r);
        void drawEntityTreeRow(Engine& engine, ecs::EntityId entity, int depth, f32 x, f32& y, f32 w, const ui::Rect& viewRect);
        void drawViewportOverlays(Engine& engine, ui::Rect vp);
        void drawOrientationViewCube(Engine& engine, ui::Rect vp);
        void drawPlayModeHud(Engine& engine, ui::Rect vp);
        void drawModals(Engine& engine);

        // Full Production Entity Inspector (EditorInspectorUI.cpp)
        void drawInspectorPanel(Engine& engine, ui::Rect r);
        void drawReflectedProperties(AcheronObject& obj, f32 x, f32& y, f32 w);

        // Bottom Studio Workbench Tabs (EditorWorkspaceUI.cpp)
        void drawBottomDock(Engine& engine, ui::Rect r);
        void drawContentBrowserTab(Engine& engine, ui::Rect r);
        void drawScriptStudioTab(Engine& engine, ui::Rect r);
        void drawLandscapeFoliageTab(Engine& engine, ui::Rect r);
        void drawSequencerTab(Engine& engine, ui::Rect r);
        void drawSurfaceStudioTab(Engine& engine, ui::Rect r);
        void drawAnimationStudioTab(Engine& engine, ui::Rect r);
        void drawClassForgeTab(Engine& engine, ui::Rect r);
        void drawEnvironmentTab(Engine& engine, ui::Rect r);
        void drawTelemetryVaultTab(Engine& engine, ui::Rect r);
        void drawConsoleTab(ui::Rect r);

        // Native GPU SDF Node Graph Canvases (EditorNodeGraphs.cpp)
        void drawConduitGraphTab(Engine& engine, ui::Rect r);
        void drawPrismGraphTab(Engine& engine, ui::Rect r);

        // Script Editor Floating Window (detachable from bottom dock)
        void drawScriptEditorWindow(Engine& engine);

        // Asset Editor Floating Window (detachable from Content Browser, linked to main editor)
        void drawAssetEditorWindow(Engine& engine);

        rhi::D3D12Device& m_device;
        std::unique_ptr<ui::AcheronUI> m_ui;
        ViewportRect m_viewportRect{ 0.0f, 0.0f, 1600.0f, 920.0f };

        // Resizable Studio Dock Dimensions
        f32 m_leftPanelW{ 268.0f };
        f32 m_rightPanelW{ 360.0f };
        f32 m_bottomDockH{ 272.0f };

        i32 m_activeBottomTab{ 0 };
        i32 m_requestedBottomTab{ -1 };
        i32 m_openMenuIdx{ -1 };

        // Outliner & Inspector state
        std::string m_hierarchyFilter;
        ecs::EntityId m_draggedEntity{ ecs::kNullEntity };
        ecs::EntityId m_ctxEntity{ ecs::kNullEntity };
        bool m_vpRbDown{ false };
        bool m_vpRbDrag{ false };
        Vec2 m_vpRbDownPos{};
        bool m_uniformScale{ false };

        // Script Editor Floating Windows (multiple simultaneous editors)
        struct ScriptEditorWindow
        {
            std::string path;
            std::string text;
            bool dirty{ false };
            bool open{ false };
            bool focused{ false };
            ui::Rect rect = { 120.0f, 100.0f, 900.0f, 650.0f };
            bool dragging{ false };
            Vec2 dragOffset{};
            i32  scrollY{ 0 };
            i32  cursorLine{ 1 };
            i32  cursorCol{ 1 };
            bool findReplaceOpen{ false };
            std::string findText;
            std::string replaceText;
        };
        std::vector<ScriptEditorWindow> m_scriptEditors;
        std::string m_scriptFindText;
        std::string m_scriptReplaceText;

        // Asset Editor Floating Windows (detachable from Content Browser, linked to main editor)
        struct AssetEditorWindow
        {
            std::string path;          // Project-relative asset path
            ContentAssetKind kind{ ContentAssetKind::Scene };
            bool open{ false };
            bool dragging{ false };
            Vec2 dragOffset{};
            ui::Rect rect = { 140.0f, 120.0f, 1000.0f, 700.0f };
            i32  scrollY{ 0 };
            std::string statusMsg{ "Ready" };
            bool statusOk{ true };
            // Hierarchy tree state for component parent-child view
            std::string hierarchyFilter;
            ecs::EntityId selectedEntity{ ecs::kNullEntity };
            bool showComponentTree{ true };
        };
        std::vector<AssetEditorWindow> m_assetEditors;

        // Conduit Visual Scripting Canvas state
        Vec2 m_conduitPan{ 20.0f, 18.0f };
        f32  m_conduitZoom{ 1.0f };
        u32  m_conduitSelectedNode{ 0 };
        u32  m_conduitDraggingNode{ 0 };
        Vec2 m_conduitDragOffset{ 0.0f, 0.0f };
        u32  m_conduitLinkFromNode{ 0 };
        u32  m_conduitLinkFromPinIdx{ 0 };
        bool m_conduitLinking{ false };
        Vec2 m_conduitAddPos{ 220.0f, 100.0f };
        std::string m_conduitStatus;

        // Prism Node Shader Graph Canvas state
        Vec2 m_prismPan{ 16.0f, 8.0f };
        f32  m_prismZoom{ 0.85f };
        u32  m_prismSelectedNode{ 0 };
        u32  m_prismDraggingNode{ 0 };
        Vec2 m_prismDragOffset{ 0.0f, 0.0f };
        u32  m_prismLinkFromNode{ 0 };
        u32  m_prismLinkFromPinIdx{ 0 };
        bool m_prismLinking{ false };
        bool m_showGeneratedHlsl{ false };
        Vec2 m_prismAddPos{ 220.0f, 100.0f };
        std::string m_prismStatus;

        // Content Browser state
        std::filesystem::path m_currentBrowserDir;
        std::string m_browserFilter;
        std::string m_newAssetName{ "NewBehavior" };
        std::string m_browserSelectedPath;
        std::string m_browserStatus;

        // Script Studio IDE (.achs) state
        std::string m_openScriptPath;
        std::string m_scriptText;
        bool m_scriptDirty{ false };
        bool m_scriptStatusOk{ true };
        std::string m_scriptStatusMsg{ "Ready — Edit AcheronScript (.achs) and press Ctrl+S to hot-reload." };

        // Package Standalone Game Modal state
        bool m_showPackagePopup{ false };
        std::string m_packageResultMsg;
        std::filesystem::path m_lastPackageOutDir;

        // Surface & Procedural Texture Studio state
        std::string m_editingMaterialName{ "SentinelArmor" };
        std::string m_newMatName{ "CustomSurface" };
        ProceduralTextureRecipe m_texRecipe{};
        std::string m_recipeName{ "AetherHex" };

        // Multi-Track Sequencer state
        i32 m_selectedKeyframe{ -1 };
        i32 m_draggingKeyframe{ -1 };

        // Animation & Rig Studio state
        i32 m_selectedBoneIdx{ -1 };

        // C++ Class Forge Wizard state
        std::string m_forgeClassName{ "PulseGuardVessel" };
        i32 m_forgeBaseIndex{ 0 };
        std::vector<ForgePropertySpec> m_forgeProps;
        std::string m_forgeStatusMsg;
        bool m_forgeStatusOk{ true };

        // Console state
        std::string m_consoleFilter;
        i32 m_consoleLevelFilter{ 0 };

        // Multiplayer UDP Connect Target state
        std::string m_netConnectIp{ "127.0.0.1" };
        i32 m_netPort{ 27015 };

        // Live GPU/FPS Sparkline Ring Buffer
        std::array<f32, 120> m_fpsHistory{};
        std::array<f32, 120> m_gpuHistory{};
        usize m_historyHead{ 0 };
    };
}
