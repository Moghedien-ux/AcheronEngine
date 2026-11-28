#pragma once

#include <Acheron/Assets/AssetManager.h>
#include <Acheron/Core/Types.h>
#include <Acheron/ECS/Entity.h>
#include <Acheron/Gameplay/GameplayFramework.h>
#include <Acheron/RHI/D3D12Device.h>
#include <Windows.h>
#include <string>
#include <vector>

struct ImFont;

namespace acheron
{
    class Engine;

    class EditorUI final : NonCopyable
    {
    public:
        EditorUI(rhi::D3D12Device& device, HWND hwnd);
        ~EditorUI();

        bool handleWin32Message(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

        void beginFrame();
        void buildLayout(Engine& engine);
        void render(ID3D12GraphicsCommandList* cmdList);

        [[nodiscard]] bool wantsCaptureMouse() const noexcept;
        [[nodiscard]] bool wantsCaptureKeyboard() const noexcept;

        void setInitialBottomTab(i32 tabIdx) noexcept { m_requestedBottomTab = tabIdx; }

        bool showHierarchy{ true };
        bool showInspector{ true };
        bool showBottomDock{ true };
        bool showViewportHud{ true };
        bool showControlsPopup{ false };
        bool minimalUiMode{ false };

    private:
        void loadStudioFonts();
        void applyAcheronTheme();

        void drawMenuBar(Engine& engine);
        void drawToolbar(Engine& engine);
        void drawHierarchyPanel(Engine& engine);
        void drawEntityTreeNode(Engine& engine, ecs::EntityId entity);
        void drawInspectorPanel(Engine& engine);
        void drawReflectedProperties(AcheronObject& obj);

        void drawBottomDock(Engine& engine);
        void drawVaultTab(Engine& engine);
        void drawConduitGraphTab(Engine& engine);
        void drawPrismGraphTab(Engine& engine);
        void drawLandscapeFoliageTab(Engine& engine);
        void drawSurfaceStudioTab(Engine& engine);
        void drawSequencerTab(Engine& engine);
        void drawClassForgeTab(Engine& engine);
        void drawEnvironmentTab(Engine& engine);
        void drawProfilerTab(Engine& engine);
        void drawConsoleTab();

        void drawViewportHud(Engine& engine);
        void drawPlayModeHud(Engine& engine);

        rhi::D3D12Device& m_device;
        ImFont* m_fontRegular{ nullptr };
        ImFont* m_fontBold{ nullptr };
        ImFont* m_fontMono{ nullptr };

        // Docked layout dimensions
        f32 m_leftPanelW{ 276.0f };
        f32 m_rightPanelW{ 358.0f };
        f32 m_bottomDockH{ 268.0f };

        // Interactive Conduit & Prism Node Graph Canvas State
        Vec2 m_conduitPan{ 16.0f, 12.0f };
        u32  m_conduitSelectedNode{ 0 };
        u32  m_conduitLinkFromNode{ 0 };
        u32  m_conduitLinkFromPinIdx{ 0 };
        bool m_conduitLinking{ false };

        Vec2 m_prismPan{ 16.0f, 12.0f };
        u32  m_prismSelectedNode{ 0 };
        u32  m_prismLinkFromNode{ 0 };
        u32  m_prismLinkFromPinIdx{ 0 };
        bool m_prismLinking{ false };
        bool m_showGeneratedHlsl{ false };

        char m_hierarchyFilter[128]{};
        char m_consoleFilter[128]{};
        bool m_uniformScale{ false };
        bool m_autoScrollConsole{ true };
        i32  m_requestedBottomTab{ -1 };

        // Surface & Procedural Texture Studio state
        std::string m_editingMaterialName{ "SentinelArmor" };
        char m_newMatName[64]{ "CustomSurface" };
        ProceduralTextureRecipe m_texRecipe{};
        char m_recipeNameBuf[64]{ "AetherHex" };

        // Sequencer state
        i32 m_selectedKeyframe{ -1 };

        // C++ Class Forge Wizard state
        char m_forgeClassName[64]{ "PulseGuardVessel" };
        i32  m_forgeBaseIndex{ 0 }; // 0=Vessel, 1=Avatar, 2=RealmDirective
        std::vector<ForgePropertySpec> m_forgeProps;
        std::string m_forgeStatusMsg;
        bool m_forgeStatusOk{ true };
    };
}
