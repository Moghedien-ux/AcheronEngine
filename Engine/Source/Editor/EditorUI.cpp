#include <Acheron/Editor/EditorUI.h>
#include <Acheron/Application/Engine.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Core/Profiler.h>
#include <Acheron/RHI/D3D12SwapChain.h>
#include <commdlg.h>
#include <imgui.h>
#include <imgui_impl_dx12.h>
#include <imgui_impl_win32.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <filesystem>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace acheron
{
    namespace
    {
        void imguiSrvAlloc(ImGui_ImplDX12_InitInfo* info,
                           D3D12_CPU_DESCRIPTOR_HANDLE* outCpu,
                           D3D12_GPU_DESCRIPTOR_HANDLE* outGpu)
        {
            auto* heap = static_cast<rhi::DescriptorHeap*>(info->UserData);
            const auto h = heap->allocate();
            *outCpu = h.cpu;
            *outGpu = h.gpu;
        }

        void imguiSrvFree(ImGui_ImplDX12_InitInfo* info,
                          D3D12_CPU_DESCRIPTOR_HANDLE cpu,
                          D3D12_GPU_DESCRIPTOR_HANDLE /*gpu*/)
        {
            auto* heap = static_cast<rhi::DescriptorHeap*>(info->UserData);
            heap->free(heap->indexFromCpu(cpu));
        }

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

        std::string saveFileDialog(HWND owner, const char* filter, const char* defaultExt, const char* title)
        {
            char buf[MAX_PATH]{ "realm.achscene" };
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

        ImTextureRef toImTex(const rhi::GpuTexture* tex)
        {
            if (!tex || !tex->isValid() || tex->srv().gpu.ptr == 0) return ImTextureRef(ImTextureID(0));
            return ImTextureRef(static_cast<ImTextureID>(tex->srv().gpu.ptr));
        }

        // Styled RGB X/Y/Z axis vector editor matching high-end studio editors
        bool drawVec3Control(const char* label, Vec3& v, f32 speed = 0.05f, f32 resetVal = 0.0f)
        {
            bool changed = false;
            ImGui::PushID(label);
            ImGui::AlignTextToFramePadding();
            ImGui::Text("%-9s", label);
            ImGui::SameLine();

            const f32 avail = ImGui::GetContentRegionAvail().x;
            const f32 itemW = (std::max)(42.0f, (avail - 64.0f) / 3.0f);

            auto axisWidget = [&](const char* ax, f32& val, const ImVec4& col) {
                ImGui::PushStyleColor(ImGuiCol_Button, col);
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(col.x * 1.2f, col.y * 1.2f, col.z * 1.2f, 1.0f));
                ImGui::PushStyleColor(ImGuiCol_ButtonActive, col);
                if (ImGui::Button(ax, ImVec2(18.0f, 0.0f)))
                {
                    val = resetVal;
                    changed = true;
                }
                ImGui::PopStyleColor(3);
                ImGui::SameLine(0.0f, 2.0f);
                ImGui::SetNextItemWidth(itemW);
                std::string id = std::string("##") + ax;
                if (ImGui::DragFloat(id.c_str(), &val, speed, -500.0f, 500.0f, "%.2f")) changed = true;
            };

            axisWidget("X", v.x, ImVec4(0.76f, 0.18f, 0.22f, 1.0f)); ImGui::SameLine(0.0f, 4.0f);
            axisWidget("Y", v.y, ImVec4(0.18f, 0.64f, 0.30f, 1.0f)); ImGui::SameLine(0.0f, 4.0f);
            axisWidget("Z", v.z, ImVec4(0.18f, 0.44f, 0.84f, 1.0f));

            ImGui::PopID();
            return changed;
        }
    }

    EditorUI::EditorUI(rhi::D3D12Device& device, HWND hwnd)
        : m_device(device)
    {
        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        io.IniFilename = nullptr;

        loadStudioFonts();
        applyAcheronTheme();

        // Seed C++ Class Forge with 2 useful starter properties
        m_forgeProps = {
            { "moveSpeed",  "Move Speed",  PropertyType::Float,  "6.0f" },
            { "glowColor",  "Glow Color",  PropertyType::Color3, "{ 0.2f, 0.85f, 1.0f }" }
        };

        ImGui_ImplWin32_Init(hwnd);

        ImGui_ImplDX12_InitInfo initInfo{};
        initInfo.Device               = m_device.device();
        initInfo.CommandQueue         = m_device.graphicsQueue();
        initInfo.NumFramesInFlight    = static_cast<int>(kFramesInFlight);
        initInfo.RTVFormat            = rhi::D3D12SwapChain::kBackBufferFormat;
        initInfo.DSVFormat            = DXGI_FORMAT_UNKNOWN;
        initInfo.SrvDescriptorHeap    = m_device.srvHeap().native();
        initInfo.UserData             = &m_device.srvHeap();
        initInfo.SrvDescriptorAllocFn = imguiSrvAlloc;
        initInfo.SrvDescriptorFreeFn  = imguiSrvFree;

        if (!ImGui_ImplDX12_Init(&initInfo))
            throw EngineException("Failed to initialize Dear ImGui DX12 backend.");

        ACH_LOG_INFO("StudioUI", "Acheron Studio 4.0 UI initialized (TrueType fonts + GPU Thumbnails + Conduit/Prism Node Graphs).");
    }

    EditorUI::~EditorUI()
    {
        m_device.waitForGpuIdle();
        ImGui_ImplDX12_Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
    }

    void EditorUI::loadStudioFonts()
    {
        namespace fs = std::filesystem;
        ImGuiIO& io = ImGui::GetIO();

        const fs::path regularPath = "C:/Windows/Fonts/segoeui.ttf";
        const fs::path boldPath    = "C:/Windows/Fonts/segoeuib.ttf";
        const fs::path monoPath    = "C:/Windows/Fonts/consola.ttf";

        if (fs::exists(regularPath))
            m_fontRegular = io.Fonts->AddFontFromFileTTF(regularPath.string().c_str(), 16.5f);
        if (fs::exists(boldPath))
            m_fontBold = io.Fonts->AddFontFromFileTTF(boldPath.string().c_str(), 16.5f);
        if (fs::exists(monoPath))
            m_fontMono = io.Fonts->AddFontFromFileTTF(monoPath.string().c_str(), 14.5f);

        if (!m_fontRegular) m_fontRegular = io.Fonts->AddFontDefault();
        if (!m_fontBold)    m_fontBold    = m_fontRegular;
        if (!m_fontMono)    m_fontMono    = m_fontRegular;
        io.FontDefault = m_fontRegular;
    }

    void EditorUI::applyAcheronTheme()
    {
        ImGuiStyle& s = ImGui::GetStyle();
        ImVec4* c = s.Colors;

        // Acheron Signature Palette: Deep Obsidian + Molten Amber + Aether Teal
        c[ImGuiCol_Text]                 = ImVec4(0.93f, 0.95f, 0.98f, 1.00f);
        c[ImGuiCol_TextDisabled]         = ImVec4(0.48f, 0.53f, 0.61f, 1.00f);
        c[ImGuiCol_WindowBg]             = ImVec4(0.068f, 0.074f, 0.092f, 0.95f);
        c[ImGuiCol_ChildBg]              = ImVec4(0.052f, 0.057f, 0.072f, 0.96f);
        c[ImGuiCol_PopupBg]              = ImVec4(0.082f, 0.090f, 0.112f, 0.98f);
        c[ImGuiCol_Border]               = ImVec4(0.18f, 0.21f, 0.27f, 0.72f);
        c[ImGuiCol_BorderShadow]         = ImVec4(0.0f, 0.0f, 0.0f, 0.35f);
        c[ImGuiCol_FrameBg]              = ImVec4(0.11f, 0.125f, 0.158f, 1.00f);
        c[ImGuiCol_FrameBgHovered]       = ImVec4(0.16f, 0.19f, 0.24f, 1.00f);
        c[ImGuiCol_FrameBgActive]        = ImVec4(0.20f, 0.26f, 0.34f, 1.00f);
        c[ImGuiCol_TitleBg]              = ImVec4(0.055f, 0.060f, 0.076f, 1.00f);
        c[ImGuiCol_TitleBgActive]        = ImVec4(0.088f, 0.098f, 0.125f, 1.00f);
        c[ImGuiCol_MenuBarBg]            = ImVec4(0.055f, 0.062f, 0.078f, 1.00f);
        c[ImGuiCol_ScrollbarBg]          = ImVec4(0.045f, 0.050f, 0.062f, 0.90f);
        c[ImGuiCol_ScrollbarGrab]        = ImVec4(0.22f, 0.26f, 0.34f, 1.00f);
        c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.32f, 0.38f, 0.48f, 1.00f);
        c[ImGuiCol_ScrollbarGrabActive]  = ImVec4(0.95f, 0.56f, 0.16f, 1.00f);
        c[ImGuiCol_CheckMark]            = ImVec4(0.16f, 0.86f, 0.94f, 1.00f);
        c[ImGuiCol_SliderGrab]           = ImVec4(0.94f, 0.54f, 0.14f, 1.00f);
        c[ImGuiCol_SliderGrabActive]     = ImVec4(1.00f, 0.68f, 0.24f, 1.00f);
        c[ImGuiCol_Button]               = ImVec4(0.135f, 0.155f, 0.198f, 1.00f);
        c[ImGuiCol_ButtonHovered]        = ImVec4(0.19f, 0.34f, 0.52f, 1.00f);
        c[ImGuiCol_ButtonActive]         = ImVec4(0.92f, 0.52f, 0.14f, 1.00f);
        c[ImGuiCol_Header]               = ImVec4(0.13f, 0.155f, 0.205f, 1.00f);
        c[ImGuiCol_HeaderHovered]        = ImVec4(0.17f, 0.28f, 0.42f, 1.00f);
        c[ImGuiCol_HeaderActive]         = ImVec4(0.88f, 0.48f, 0.14f, 0.90f);
        c[ImGuiCol_Tab]                  = ImVec4(0.085f, 0.096f, 0.125f, 1.00f);
        c[ImGuiCol_TabHovered]           = ImVec4(0.18f, 0.34f, 0.52f, 1.00f);
        c[ImGuiCol_TabSelected]          = ImVec4(0.14f, 0.24f, 0.36f, 1.00f);
        c[ImGuiCol_TabSelectedOverline]  = ImVec4(0.96f, 0.56f, 0.16f, 1.00f);
        c[ImGuiCol_Separator]            = ImVec4(0.18f, 0.21f, 0.28f, 0.80f);
        c[ImGuiCol_PlotLines]            = ImVec4(0.16f, 0.86f, 0.96f, 1.00f);
        c[ImGuiCol_PlotHistogram]        = ImVec4(0.96f, 0.56f, 0.16f, 1.00f);

        s.WindowRounding       = 0.0f; // Crisp seamless studio docking edges
        s.ChildRounding        = 6.0f;
        s.FrameRounding        = 5.0f;
        s.GrabRounding         = 4.0f;
        s.PopupRounding        = 6.0f;
        s.TabRounding          = 5.0f;
        s.ScrollbarRounding    = 6.0f;
        s.WindowBorderSize     = 1.0f;
        s.FrameBorderSize      = 0.0f;
        s.WindowPadding        = ImVec2(10.0f, 8.0f);
        s.FramePadding         = ImVec2(8.0f, 4.5f);
        s.ItemSpacing          = ImVec2(8.0f, 6.0f);
        s.IndentSpacing        = 15.0f;
        s.ScrollbarSize        = 11.0f;
    }

    bool EditorUI::handleWin32Message(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
    {
        return ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp) != 0;
    }

    bool EditorUI::wantsCaptureMouse() const noexcept
    {
        return ImGui::GetCurrentContext() && ImGui::GetIO().WantCaptureMouse;
    }

    bool EditorUI::wantsCaptureKeyboard() const noexcept
    {
        return ImGui::GetCurrentContext() && ImGui::GetIO().WantCaptureKeyboard;
    }

    void EditorUI::beginFrame()
    {
        ImGui_ImplDX12_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
    }

    void EditorUI::render(ID3D12GraphicsCommandList* cmdList)
    {
        ImGui::Render();
        ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), cmdList);
    }

    void EditorUI::buildLayout(Engine& engine)
    {
        drawMenuBar(engine);
        drawToolbar(engine);

        if (!minimalUiMode)
        {
            if (showHierarchy)  drawHierarchyPanel(engine);
            if (showInspector)  drawInspectorPanel(engine);
            if (showBottomDock) drawBottomDock(engine);
        }

        if (engine.mode() != EngineMode::Edit)
        {
            drawPlayModeHud(engine);
        }
        else if (showViewportHud)
        {
            drawViewportHud(engine);
        }

        if (showControlsPopup)
        {
            ImGui::SetNextWindowSize(ImVec2(500, 410), ImGuiCond_FirstUseEver);
            if (ImGui::Begin("Acheron Studio — Controls & Keybindings", &showControlsPopup))
            {
                ImGui::PushFont(m_fontBold);
                ImGui::TextColored(ImVec4(0.96f, 0.58f, 0.18f, 1.0f), "Studio Viewport Navigation");
                ImGui::PopFont();
                ImGui::BulletText("RMB + Drag / WASD / Q E : Fly Camera (+Shift Boost, Wheel Speed)");
                ImGui::BulletText("Alt + LMB / MMB Drag    : Orbit Focus / Pan Camera");
                ImGui::BulletText("LMB Click / W E R       : Pick Entity / Move, Rotate, Scale Gizmo");
                ImGui::BulletText("Ctrl + Gizmo Drag       : Grid & Angle Snap (0.25m / 15 deg)");
                ImGui::BulletText("F / Ctrl+D / Delete     : Focus / Duplicate / Delete Entity");
                ImGui::Spacing();
                ImGui::PushFont(m_fontBold);
                ImGui::TextColored(ImVec4(0.18f, 0.88f, 0.96f, 1.0f), "Play Mode & Avatar Controls");
                ImGui::PopFont();
                ImGui::BulletText("WASD + Shift            : Move & Sprint (auto skeletal blending)");
                ImGui::BulletText("Space (x2) / E / H      : Jump & Double-Jump / Air Dash / Wave Emote");
                ImGui::BulletText("RMB Drag / V / Tab      : Orbit Camera / 1st-3rd Person / FreeCam");
                ImGui::BulletText("G / Esc                 : Launch Kinetic Orb / Stop Play Mode");
                ImGui::Spacing();
                ImGui::PushFont(m_fontBold);
                ImGui::TextColored(ImVec4(0.45f, 0.94f, 0.56f, 1.0f), "Assets & Pipeline");
                ImGui::PopFont();
                ImGui::BulletText("Drag & Drop             : .glb, .gltf, .obj, .png/.jpg, .achscene");
                ImGui::BulletText("F5 / F11 / F12          : Hot-Reload HLSL / Clean Viewport / Screenshot");
            }
            ImGui::End();
        }
    }

    void EditorUI::drawMenuBar(Engine& engine)
    {
        if (!ImGui::BeginMainMenuBar()) return;

        ImGui::PushFont(m_fontBold);
        ImGui::TextColored(ImVec4(0.98f, 0.58f, 0.16f, 1.0f), "ACHERON");
        ImGui::PopFont();
        ImGui::TextDisabled("4.0");
        ImGui::SameLine(0.0f, 12.0f);

        if (ImGui::BeginMenu("File"))
        {
            if (ImGui::MenuItem("New Empty Realm")) engine.createNewEmptyScene();
            if (ImGui::BeginMenu("Open Realm Preset"))
            {
                if (ImGui::MenuItem("Citadel Highland Valley (Open World + AI + VFX)")) engine.loadPreset(ScenePreset::PbrShowcase);
                if (ImGui::MenuItem("Arena Relic Trial (Playable Game Mode)"))          engine.loadPreset(ScenePreset::ArenaRelicTrial);
                if (ImGui::MenuItem("Physics Citadel Siege (Demolition)"))              engine.loadPreset(ScenePreset::PhysicsDemolition);
                if (ImGui::MenuItem("Alpine Peaks & Landscape Sculptor"))               engine.loadPreset(ScenePreset::OutdoorTerrain);
                if (ImGui::MenuItem("Material & Shader Lab"))                           engine.loadPreset(ScenePreset::SolarOrrery);
                ImGui::EndMenu();
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Save Realm..."))
            {
                if (auto p = saveFileDialog(engine.window().handle(), "Acheron Realm (*.achscene)\0*.achscene\0All Files\0*.*\0", "achscene", "Save Realm"); !p.empty())
                    engine.saveSceneToPath(p);
            }
            if (ImGui::MenuItem("Open Realm..."))
            {
                if (auto p = openFileDialog(engine.window().handle(), "Acheron Realm (*.achscene)\0*.achscene\0All Files\0*.*\0", "Open Realm"); !p.empty())
                    engine.loadSceneFromPath(p);
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Import 3D Model (.glb / .gltf)..."))
            {
                if (auto p = openFileDialog(engine.window().handle(), "glTF 2.0 (*.glb;*.gltf)\0*.glb;*.gltf\0All Files\0*.*\0", "Import glTF 2.0 Model"); !p.empty())
                    engine.importGltfFromPath(p);
            }
            if (ImGui::MenuItem("Import Wavefront Mesh (.obj)..."))
            {
                if (auto p = openFileDialog(engine.window().handle(), "Wavefront OBJ (*.obj)\0*.obj\0All Files\0*.*\0", "Import OBJ Mesh"); !p.empty())
                    engine.importObjFromPath(p);
            }
            if (ImGui::MenuItem("Import Texture (.png / .jpg / .bmp)..."))
            {
                if (auto p = openFileDialog(engine.window().handle(), "Images (*.png;*.jpg;*.jpeg;*.bmp)\0*.png;*.jpg;*.jpeg;*.bmp\0All Files\0*.*\0", "Import Texture"); !p.empty())
                    engine.importTextureFromPath(p);
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Capture Screenshot", "F12")) engine.requestScreenshot("acheron_screenshot.bmp");
            if (ImGui::MenuItem("Exit", "Alt+F4")) engine.requestQuit();
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Edit"))
        {
            if (ImGui::MenuItem("Undo", "Ctrl+Z", false, engine.canUndo())) engine.undo();
            if (ImGui::MenuItem("Redo", "Ctrl+Y", false, engine.canRedo())) engine.redo();
            ImGui::Separator();
            const bool hasSel = engine.selectedEntity().isValid();
            if (ImGui::MenuItem("Duplicate Selected", "Ctrl+D", false, hasSel))
            {
                engine.pushUndoSnapshot();
                engine.setSelectedEntity(engine.scene().duplicateEntity(engine.selectedEntity()));
            }
            if (ImGui::MenuItem("Delete Selected", "Del", false, hasSel))
            {
                engine.pushUndoSnapshot();
                engine.scene().destroyEntity(engine.selectedEntity());
                engine.setSelectedEntity(ecs::kNullEntity);
            }
            if (ImGui::MenuItem("Reset Studio Camera")) engine.camera().reset();
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Create"))
        {
            if (ImGui::MenuItem("Playable Valkyrie Sentinel (23-Bone Skinned)"))
            {
                engine.pushUndoSnapshot();
                const Vec3 p = engine.camera().position() + engine.camera().forward() * 6.0f;
                const f32 gy = engine.scene().sampleGroundHeight(p.x, p.z);
                const auto e = engine.scene().spawnCharacter(engine.assets(), "Sentinel_Avatar", { p.x, gy, p.z }, "SentinelAvatar", "Idle");
                engine.scene().updateAnimations(0.0f, engine.assets(), false);
                engine.scene().updateWorldTransforms();
                engine.setSelectedEntity(e);
            }
            if (ImGui::MenuItem("Aether Golem Guardian (17-Bone AI Skinned)"))
            {
                engine.pushUndoSnapshot();
                const Vec3 p = engine.camera().position() + engine.camera().forward() * 7.0f;
                const f32 gy = engine.scene().sampleGroundHeight(p.x, p.z);
                const auto e = engine.scene().spawnGolem(engine.assets(), "Aether_Golem_NPC", { p.x, gy, p.z },
                    { { p.x - 4.0f, gy, p.z }, { p.x + 4.0f, gy, p.z } });
                engine.scene().updateAnimations(0.0f, engine.assets(), false);
                engine.scene().updateWorldTransforms();
                engine.setSelectedEntity(e);
            }
            if (ImGui::MenuItem("Ember Fire Brazier (HDR Particles + Light)"))
            {
                engine.pushUndoSnapshot();
                const Vec3 p = engine.camera().position() + engine.camera().forward() * 6.0f;
                const f32 gy = engine.scene().sampleGroundHeight(p.x, p.z);
                const auto e = engine.scene().spawnWorldProp(engine.assets(), "Brazier_Fire", "BrazierStand", { p.x, gy, p.z });
                ecs::EmberEmitterComponent em;
                em.settings = EmberEmitterSettings::fromPreset(EmberPreset::Campfire);
                em.settings.localOffset = { 0, 1.36f, 0 };
                engine.scene().registry().emplace<ecs::EmberEmitterComponent>(e, std::move(em));
                engine.scene().updateWorldTransforms();
                engine.setSelectedEntity(e);
            }
            if (ImGui::MenuItem("Relic Artifact (Conduit + Collectible)"))
            {
                engine.pushUndoSnapshot();
                const Vec3 p = engine.camera().position() + engine.camera().forward() * 5.5f;
                const auto e = engine.scene().spawnWorldProp(engine.assets(), "Relic_Artifact", "RelicArtifact", p, Vec3::one(), 0.0f, false);
                ecs::VesselComponent vc; vc.instantiate("RelicPickupVessel", e);
                engine.scene().registry().emplace<ecs::VesselComponent>(e, std::move(vc));
                engine.scene().updateWorldTransforms();
                engine.setSelectedEntity(e);
            }
            ImGui::Separator();
            auto spawnWorld = [&](const char* lbl, const char* mesh) {
                if (ImGui::MenuItem(lbl))
                {
                    engine.pushUndoSnapshot();
                    const Vec3 p = engine.camera().position() + engine.camera().forward() * 7.5f;
                    const f32 gy = engine.scene().sampleGroundHeight(p.x, p.z);
                    const auto e = engine.scene().spawnWorldProp(engine.assets(), mesh, mesh, { p.x, gy, p.z });
                    engine.scene().updateWorldTransforms();
                    engine.setSelectedEntity(e);
                }
            };
            spawnWorld("Ancient Fluted Column",   "AncientColumn");
            spawnWorld("Ruined Stone Archway",    "RuinedArch");
            spawnWorld("Basalt Runic Obelisk",    "RunicObelisk");
            spawnWorld("Oak Tree (Wind Foliage)", "OakTree");
            spawnWorld("Alpine Pine Tree",        "PineTree");
            spawnWorld("Sculpted Boulder",        "SculptedBoulder");
            spawnWorld("Aether Crystal Cluster",  "AetherCrystalCluster");
            ImGui::Separator();
            auto spawnAtView = [&](const char* name, const char* mesh, const char* mat, ecs::ColliderShape col) {
                engine.pushUndoSnapshot();
                const Vec3 p = engine.camera().position() + engine.camera().forward() * 6.0f;
                const auto e = engine.scene().spawnPrimitive(engine.assets(), name, mesh, mat, p, Vec3::one(), ecs::BodyType::Dynamic, 2.0f, col);
                engine.scene().updateWorldTransforms();
                engine.setSelectedEntity(e);
            };
            if (ImGui::MenuItem("Cube"))     spawnAtView("Cube",     "Cube",     "ObsidianHex",    ecs::ColliderShape::Box);
            if (ImGui::MenuItem("Sphere"))   spawnAtView("Sphere",   "Sphere",   "PolishedChrome", ecs::ColliderShape::Sphere);
            if (ImGui::MenuItem("Capsule"))  spawnAtView("Capsule",  "Capsule",  "CobaltCeramic",  ecs::ColliderShape::Capsule);
            if (ImGui::MenuItem("Cylinder")) spawnAtView("Cylinder", "Cylinder", "BrushedSteel",   ecs::ColliderShape::Box);
            if (ImGui::MenuItem("Cone"))     spawnAtView("Cone",     "Cone",     "LacquerCrimson", ecs::ColliderShape::Box);
            if (ImGui::MenuItem("Torus"))    spawnAtView("Torus",    "Torus",    "BrushedGold",    ecs::ColliderShape::Box);
            ImGui::Separator();
            if (ImGui::MenuItem("Point Light"))
            {
                engine.pushUndoSnapshot();
                const Vec3 p = engine.camera().position() + engine.camera().forward() * 5.0f;
                const auto e = engine.scene().spawnLight("PointLight", ecs::LightType::Point, p, { 1.0f, 0.85f, 0.65f }, 20.0f, 16.0f);
                engine.scene().updateWorldTransforms();
                engine.setSelectedEntity(e);
            }
            if (ImGui::MenuItem("Spot Light"))
            {
                engine.pushUndoSnapshot();
                const Vec3 p = engine.camera().position() + engine.camera().forward() * 5.0f;
                const auto e = engine.scene().spawnLight("SpotLight", ecs::LightType::Spot, p, { 0.85f, 0.92f, 1.0f }, 30.0f, 22.0f);
                engine.scene().updateWorldTransforms();
                engine.setSelectedEntity(e);
            }
            if (ImGui::MenuItem("Empty Entity"))
            {
                engine.pushUndoSnapshot();
                const auto e = engine.scene().createEntity("EmptyEntity");
                engine.scene().updateWorldTransforms();
                engine.setSelectedEntity(e);
            }
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Tools"))
        {
            if (ImGui::MenuItem("Conduit Visual Scripting Graph"))   { showBottomDock = true; m_requestedBottomTab = 1; }
            if (ImGui::MenuItem("Prism Node Shader Graph (DXC 6.0)")) { showBottomDock = true; m_requestedBottomTab = 2; }
            if (ImGui::MenuItem("Landscape Sculptor & Foliage"))     { showBottomDock = true; m_requestedBottomTab = 3; }
            if (ImGui::MenuItem("Surface & Texture Studio"))         { showBottomDock = true; m_requestedBottomTab = 4; }
            if (ImGui::MenuItem("Motion Sequencer"))                 { showBottomDock = true; m_requestedBottomTab = 5; }
            if (ImGui::MenuItem("New C++ Class (Class Forge)..."))   { showBottomDock = true; m_requestedBottomTab = 6; }
            ImGui::Separator();
            if (ImGui::MenuItem("Hot-Reload HLSL Shaders", "F5")) engine.renderer().reloadShaders();
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("View"))
        {
            auto& rs = engine.renderer().settings();
            ImGui::MenuItem("Realm Outliner", nullptr, &showHierarchy);
            ImGui::MenuItem("Inspector", nullptr, &showInspector);
            ImGui::MenuItem("Studio Dock", nullptr, &showBottomDock);
            ImGui::MenuItem("Viewport HUD", nullptr, &showViewportHud);
            ImGui::MenuItem("Clean Viewport Mode", "F11", &minimalUiMode);
            ImGui::Separator();
            ImGui::MenuItem("FXAA Anti-Aliasing", nullptr, &rs.fxaaEnabled);
            ImGui::MenuItem("Wireframe Mode", "Z", &rs.wireframeMode);
            ImGui::MenuItem("Show World Grid", nullptr, &rs.showGrid);
            ImGui::MenuItem("Show Physics Colliders", nullptr, &rs.showColliders);
            ImGui::MenuItem("Show Light Gizmos", nullptr, &rs.showLightGizmos);
            ImGui::MenuItem("Frustum Culling", nullptr, &rs.frustumCulling);

            if (ImGui::BeginMenu("Shading Buffer View"))
            {
                const char* names[] = { "Lit PBR", "Albedo", "World Normals", "Roughness", "Metallic", "Shadows", "CSM Shadow Cascades", "Compute GTAO" };
                for (u32 i = 0; i < 8; ++i)
                    if (ImGui::MenuItem(names[i], nullptr, static_cast<u32>(rs.debugViewMode) == i))
                        rs.debugViewMode = static_cast<DebugViewMode>(i);
                ImGui::EndMenu();
            }
            ImGui::Separator();
            bool vsync = engine.swapChain().isVSync();
            if (ImGui::MenuItem("V-Sync", nullptr, &vsync)) engine.swapChain().setVSync(vsync);
            if (ImGui::MenuItem("Toggle Fullscreen", "Alt+Enter")) engine.window().toggleFullscreen();
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Help"))
        {
            ImGui::MenuItem("Controls & Keybindings", nullptr, &showControlsPopup);
            ImGui::EndMenu();
        }

        const auto& ai = engine.device().adapterInfo();
        const std::string badge = std::format("DX12 {}  |  {}  |  {:.0f} FPS ({:.2f} ms GPU)",
            ai.maxShaderModel, ai.name, engine.timer().fps(), Profiler::instance().lastTotalGpuMs());
        const f32 textW = ImGui::CalcTextSize(badge.c_str()).x;
        ImGui::SetCursorPosX((std::max)(ImGui::GetCursorPosX() + 16.0f, ImGui::GetWindowWidth() - textW - 14.0f));
        ImGui::TextColored(ImVec4(0.32f, 0.84f, 0.96f, 1.0f), "%s", badge.c_str());

        ImGui::EndMainMenuBar();
    }

    void EditorUI::drawToolbar(Engine& engine)
    {
        const ImGuiIO& io = ImGui::GetIO();
        const f32 menuH = ImGui::GetFrameHeight();
        const f32 barH  = 42.0f;

        ImGui::SetNextWindowPos(ImVec2(0.0f, menuH), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(io.DisplaySize.x, barH), ImGuiCond_Always);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 7.0f));
        const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                       ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoCollapse;

        if (ImGui::Begin("##StudioToolbar", nullptr, flags))
        {
            // Subtle bottom accent stripe (amber in Edit, emerald in Play)
            ImDrawList* dl = ImGui::GetWindowDrawList();
            const ImVec2 wp = ImGui::GetWindowPos();
            const ImVec2 ws = ImGui::GetWindowSize();
            const ImU32 accentCol = (engine.mode() == EngineMode::Play)
                ? IM_COL32(36, 214, 128, 220) : IM_COL32(244, 142, 38, 180);
            dl->AddRectFilled(ImVec2(wp.x, wp.y + ws.y - 2.0f), ImVec2(wp.x + ws.x, wp.y + ws.y), accentCol);

            // Mode Switcher Pills: Select | Landscape | Foliage
            auto toolBtn = [&](const char* lbl, EditorToolMode tm, i32 jumpTab = -1) {
                const bool act = (engine.toolMode() == tm);
                if (act) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.14f, 0.54f, 0.68f, 1.0f));
                if (ImGui::Button(lbl, ImVec2(0, 26)))
                {
                    engine.setToolMode(tm);
                    if (jumpTab >= 0) { showBottomDock = true; m_requestedBottomTab = jumpTab; }
                }
                if (act) ImGui::PopStyleColor();
            };
            toolBtn("Select", EditorToolMode::Select); ImGui::SameLine(0, 3);
            toolBtn("Landscape", EditorToolMode::LandscapeSculpt, 3); ImGui::SameLine(0, 3);
            toolBtn("Foliage", EditorToolMode::FoliagePaint, 3); ImGui::SameLine(0, 12);

            auto& gizmo = engine.gizmo();
            auto modeBtn = [&](const char* label, GizmoMode m) {
                const bool active = (engine.toolMode() == EditorToolMode::Select && gizmo.mode == m);
                if (active) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.88f, 0.48f, 0.14f, 1.0f));
                if (ImGui::Button(label, ImVec2(0, 26))) { engine.setToolMode(EditorToolMode::Select); gizmo.mode = m; }
                if (active) ImGui::PopStyleColor();
            };

            modeBtn("Move", GizmoMode::Translate); ImGui::SameLine(0, 3);
            modeBtn("Rotate", GizmoMode::Rotate); ImGui::SameLine(0, 3);
            modeBtn("Scale", GizmoMode::Scale);   ImGui::SameLine(0, 4);

            if (ImGui::Button(gizmo.space == GizmoSpace::World ? "World" : "Local", ImVec2(54, 26)))
                gizmo.space = (gizmo.space == GizmoSpace::World) ? GizmoSpace::Local : GizmoSpace::World;

            ImGui::SameLine(0.0f, 20.0f);

            // Centered Play / Pause / Step / Stop Transport with custom vector icons
            const EngineMode mode = engine.mode();
            if (mode == EngineMode::Edit)
            {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.56f, 0.34f, 1.0f));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.16f, 0.68f, 0.42f, 1.0f));
                if (ImGui::Button("   Play Realm", ImVec2(114, 26))) engine.enterPlayMode();
                const ImVec2 rMin = ImGui::GetItemRectMin();
                const ImVec2 rMax = ImGui::GetItemRectMax();
                const f32 cy = (rMin.y + rMax.y) * 0.5f;
                dl->AddTriangleFilled(ImVec2(rMin.x + 12, cy - 5), ImVec2(rMin.x + 12, cy + 5),
                                      ImVec2(rMin.x + 21, cy), IM_COL32(255, 255, 255, 240));
                ImGui::PopStyleColor(2);
            }
            else
            {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.76f, 0.20f, 0.22f, 1.0f));
                if (ImGui::Button("   Stop", ImVec2(76, 26))) engine.stopPlayMode();
                const ImVec2 rMin = ImGui::GetItemRectMin();
                const ImVec2 rMax = ImGui::GetItemRectMax();
                const f32 cy = (rMin.y + rMax.y) * 0.5f;
                dl->AddRectFilled(ImVec2(rMin.x + 11, cy - 4.5f), ImVec2(rMin.x + 20, cy + 4.5f), IM_COL32(255, 255, 255, 240));
                ImGui::PopStyleColor();

                ImGui::SameLine();
                if (ImGui::Button(mode == EngineMode::Paused ? "Resume" : "Pause", ImVec2(66, 26)))
                    engine.togglePauseMode();
                ImGui::SameLine();
                if (ImGui::Button("Step", ImVec2(50, 26))) engine.stepSingleFrame();
                if (engine.possessedAvatar().isValid())
                {
                    ImGui::SameLine();
                    if (ImGui::Button(engine.isUsingAvatarCamera() ? "Cam: Avatar (Tab)" : "Cam: Free (Tab)", ImVec2(124, 26)))
                        engine.toggleAvatarCamera();
                }
            }

            ImGui::SameLine(0.0f, 10.0f);
            if (ImGui::Button("Fire Orb (G)", ImVec2(88, 26))) engine.launchPhysicsProjectile();
            ImGui::SameLine(0, 4);
            if (ImGui::Button("Conduit", ImVec2(66, 26))) { showBottomDock = true; m_requestedBottomTab = 1; }
            ImGui::SameLine(0, 4);
            if (ImGui::Button("Prism", ImVec2(54, 26))) { showBottomDock = true; m_requestedBottomTab = 2; }
            ImGui::SameLine(0, 4);
            if (ImGui::Button("+ C++", ImVec2(54, 26))) { showBottomDock = true; m_requestedBottomTab = 6; }

            ImGui::SameLine(0.0f, 16.0f);
            ImGui::PushItemWidth(92.0f);
            ImGui::SliderFloat("Fly", &engine.camera().moveSpeed, 1.5f, 35.0f, "%.1f");
            ImGui::PopItemWidth();

            ImGui::SameLine(0.0f, 16.0f);
            ImGui::TextColored(ImVec4(0.18f, 0.86f, 0.96f, 1.0f), "Directive: %s", engine.scene().directiveClassName().c_str());
        }
        ImGui::End();
        ImGui::PopStyleVar();
    }

    void EditorUI::drawHierarchyPanel(Engine& engine)
    {
        const ImGuiIO& io = ImGui::GetIO();
        const f32 topY    = ImGui::GetFrameHeight() + 42.0f;
        const f32 bottomH = showBottomDock ? m_bottomDockH : 0.0f;
        const f32 panelH  = (std::max)(180.0f, io.DisplaySize.y - topY - bottomH);

        ImGui::SetNextWindowPos(ImVec2(0.0f, topY), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(m_leftPanelW, panelH), ImGuiCond_Always);
        const ImGuiWindowFlags flags = ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize;

        if (ImGui::Begin("Realm Outliner", &showHierarchy, flags))
        {
            // Quick Realm Directive Switcher Pill
            ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.09f, 0.13f, 0.18f, 1.0f));
            ImGui::BeginChild("##DirectivePill", ImVec2(0, 56), true);
            ImGui::PushFont(m_fontBold);
            ImGui::TextColored(ImVec4(0.18f, 0.86f, 0.96f, 1.0f), "%s", engine.scene().name().c_str());
            ImGui::PopFont();
            const auto dirs = ClassRegistry::instance().listByCategory(ClassCategory::RealmDirective);
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::BeginCombo("##DirCombo", engine.scene().directiveClassName().c_str()))
            {
                for (const auto* d : dirs)
                {
                    if (ImGui::Selectable(d->name.c_str(), engine.scene().directiveClassName() == d->name))
                        engine.scene().setDirectiveClass(d->name);
                }
                ImGui::EndCombo();
            }
            ImGui::EndChild();
            ImGui::PopStyleColor();

            ImGui::SetNextItemWidth(-1.0f);
            ImGui::InputTextWithHint("##HierFilter", "Filter entities...", m_hierarchyFilter, sizeof(m_hierarchyFilter));
            ImGui::Separator();

            ImGui::BeginChild("##HierTree", ImVec2(0, -28.0f), false);
            for (const auto root : engine.scene().rootEntities()) drawEntityTreeNode(engine, root);
            if (ImGui::IsWindowHovered() && ImGui::IsMouseClicked(0) && !ImGui::IsAnyItemHovered())
                engine.setSelectedEntity(ecs::kNullEntity);
            ImGui::EndChild();

            ImGui::Separator();
            ImGui::TextDisabled("Entities: %zu   |   [A] Avatar [S] Rig [V] Class [L] Light",
                engine.scene().registry().entityCount());
        }
        ImGui::End();
    }

    void EditorUI::drawEntityTreeNode(Engine& engine, ecs::EntityId entity)
    {
        auto& reg = engine.scene().registry();
        const auto* tag = reg.tryGet<ecs::TagComponent>(entity);
        const auto* tr  = reg.tryGet<ecs::TransformComponent>(entity);
        if (!tag || !tr) return;

        if (m_hierarchyFilter[0] != '\0')
        {
            std::string lowerName = tag->name, lowerFilt = m_hierarchyFilter;
            auto toLowerChar = [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); };
            std::transform(lowerName.begin(), lowerName.end(), lowerName.begin(), toLowerChar);
            std::transform(lowerFilt.begin(), lowerFilt.end(), lowerFilt.begin(), toLowerChar);
            if (lowerName.find(lowerFilt) == std::string::npos)
            {
                for (const auto child : tr->children) drawEntityTreeNode(engine, child);
                return;
            }
        }

        const bool isLeaf = tr->children.empty();
        ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_DefaultOpen;
        if (isLeaf) flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
        if (engine.selectedEntity() == entity) flags |= ImGuiTreeNodeFlags_Selected;

        std::string badges;
        ImVec4 textCol(0.92f, 0.94f, 0.97f, 1.0f);
        if (const auto* vc = reg.tryGet<ecs::VesselComponent>(entity); vc && vc->instance)
        {
            if (vc->instance->classCategory() == ClassCategory::Avatar)
            {
                badges += " [A]";
                textCol = ImVec4(0.24f, 0.90f, 0.98f, 1.0f);
            }
            else
            {
                badges += " [V]";
                textCol = ImVec4(0.98f, 0.72f, 0.28f, 1.0f);
            }
        }
        if (reg.has<ecs::AnimatorComponent>(entity))     badges += " [S]";
        if (reg.has<ecs::ConduitComponent>(entity))      badges += " [C]";
        if (reg.has<ecs::EmberEmitterComponent>(entity)) badges += " [P]";
        if (reg.has<ecs::NavAgentComponent>(entity))     badges += " [AI]";
        if (reg.has<ecs::MotionTrackComponent>(entity))  badges += " [K]";
        if (reg.has<ecs::LightComponent>(entity))        badges += " [L]";
        if (!tag->active) textCol = ImVec4(0.44f, 0.48f, 0.54f, 1.0f);

        ImGui::PushStyleColor(ImGuiCol_Text, textCol);
        const bool open = ImGui::TreeNodeEx(reinterpret_cast<void*>(static_cast<uintptr_t>(entity.pack())),
            flags, "%s%s", tag->name.c_str(), badges.c_str());
        ImGui::PopStyleColor();

        if (ImGui::IsItemClicked()) engine.setSelectedEntity(entity);

        if (ImGui::BeginPopupContextItem())
        {
            engine.setSelectedEntity(entity);
            if (ImGui::MenuItem("Focus Camera (F)")) engine.camera().focusOn(tr->worldPosition, 6.0f);
            if (ImGui::MenuItem("Duplicate"))
            {
                engine.pushUndoSnapshot();
                engine.setSelectedEntity(engine.scene().duplicateEntity(entity));
            }
            if (ImGui::MenuItem("Add Child Entity"))
            {
                engine.pushUndoSnapshot();
                const auto child = engine.scene().spawnPrimitive(engine.assets(), "Child_Part", "Cube", "CobaltCeramic",
                    { 0.0f, 1.4f, 0.0f }, { 0.6f, 0.6f, 0.6f }, ecs::BodyType::Kinematic);
                engine.scene().setParent(child, entity, false);
                engine.setSelectedEntity(child);
            }
            if (tr->parent.isValid() && ImGui::MenuItem("Unparent"))
            {
                engine.pushUndoSnapshot();
                engine.scene().setParent(entity, ecs::kNullEntity, true);
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Delete"))
            {
                engine.pushUndoSnapshot();
                engine.scene().destroyEntity(entity);
                engine.setSelectedEntity(ecs::kNullEntity);
            }
            ImGui::EndPopup();
        }

        if (open && !isLeaf)
        {
            auto childrenCopy = tr->children;
            for (const auto child : childrenCopy)
                if (reg.isAlive(child)) drawEntityTreeNode(engine, child);
            ImGui::TreePop();
        }
    }

    void EditorUI::drawReflectedProperties(AcheronObject& obj)
    {
        const auto props = ClassRegistry::instance().collectAllProperties(obj.className());
        if (props.empty())
        {
            ImGui::TextDisabled("No reflected properties.");
            return;
        }
        for (const auto* p : props)
        {
            void* ptr = p->ptrGetter(&obj);
            ImGui::PushID(p->name.c_str());
            switch (p->type)
            {
                case PropertyType::Bool:
                    ImGui::Checkbox(p->displayName.c_str(), static_cast<bool*>(ptr));
                    break;
                case PropertyType::Int:
                    ImGui::DragInt(p->displayName.c_str(), static_cast<i32*>(ptr), 1.0f,
                        static_cast<i32>(p->minVal), static_cast<i32>(p->maxVal));
                    break;
                case PropertyType::Float:
                    ImGui::SliderFloat(p->displayName.c_str(), static_cast<f32*>(ptr), p->minVal, p->maxVal, "%.2f");
                    break;
                case PropertyType::Vec3:
                    drawVec3Control(p->displayName.c_str(), *static_cast<Vec3*>(ptr), p->step);
                    break;
                case PropertyType::Color3:
                    ImGui::ColorEdit3(p->displayName.c_str(), &static_cast<Vec3*>(ptr)->x);
                    break;
                case PropertyType::String:
                {
                    auto* s = static_cast<std::string*>(ptr);
                    char buf[128]{};
                    strncpy_s(buf, s->c_str(), sizeof(buf) - 1);
                    if (ImGui::InputText(p->displayName.c_str(), buf, sizeof(buf))) *s = buf;
                    break;
                }
            }
            ImGui::PopID();
        }
    }

    void EditorUI::drawInspectorPanel(Engine& engine)
    {
        const ImGuiIO& io = ImGui::GetIO();
        const f32 topY    = ImGui::GetFrameHeight() + 42.0f;
        const f32 bottomH = showBottomDock ? m_bottomDockH : 0.0f;
        const f32 panelH  = (std::max)(180.0f, io.DisplaySize.y - topY - bottomH);

        ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x - m_rightPanelW, topY), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(m_rightPanelW, panelH), ImGuiCond_Always);
        const ImGuiWindowFlags flags = ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize;

        if (!ImGui::Begin("Inspector", &showInspector, flags))
        {
            ImGui::End();
            return;
        }

        const auto sel = engine.selectedEntity();
        auto& reg = engine.scene().registry();
        if (!sel.isValid() || !reg.isAlive(sel))
        {
            ImGui::PushFont(m_fontBold);
            ImGui::TextColored(ImVec4(0.18f, 0.86f, 0.96f, 1.0f), "Realm Directive Settings");
            ImGui::PopFont();
            ImGui::TextWrapped("Select any entity in the viewport or Outliner to inspect its components, C++ class, animations, and PBR surface.");
            ImGui::Separator();
            if (auto* dir = engine.scene().directive())
            {
                ImGui::Text("Active Directive: %s", dir->className());
                drawReflectedProperties(*dir);
            }
            ImGui::End();
            return;
        }

        // Entity Header
        if (auto* tag = reg.tryGet<ecs::TagComponent>(sel))
        {
            ImGui::Checkbox("##Act", &tag->active);
            ImGui::SameLine();
            char buf[128]{};
            strncpy_s(buf, tag->name.c_str(), sizeof(buf) - 1);
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::InputText("##EntityName", buf, sizeof(buf))) tag->name = buf;
        }

        if (ImGui::Button("Focus (F)", ImVec2(92, 0)))
            if (const auto* tr = reg.tryGet<ecs::TransformComponent>(sel)) engine.camera().focusOn(tr->worldPosition, 6.0f);
        ImGui::SameLine();
        if (ImGui::Button("Duplicate", ImVec2(96, 0)))
        {
            engine.pushUndoSnapshot();
            engine.setSelectedEntity(engine.scene().duplicateEntity(sel));
            ImGui::End();
            return;
        }
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.58f, 0.16f, 0.18f, 1.0f));
        if (ImGui::Button("Delete", ImVec2(-1, 0)))
        {
            engine.pushUndoSnapshot();
            engine.scene().destroyEntity(sel);
            engine.setSelectedEntity(ecs::kNullEntity);
            ImGui::PopStyleColor();
            ImGui::End();
            return;
        }
        ImGui::PopStyleColor();
        ImGui::Separator();

        // 1. Transform
        if (auto* tr = reg.tryGet<ecs::TransformComponent>(sel))
        {
            if (ImGui::CollapsingHeader("Transform", ImGuiTreeNodeFlags_DefaultOpen))
            {
                bool changed = drawVec3Control("Position", tr->position, 0.05f, 0.0f);
                Vec3 deg = tr->rotation.toEulerDegrees();
                if (drawVec3Control("Rotation", deg, 0.8f, 0.0f))
                {
                    tr->rotation = Quat::fromEulerDegrees(deg);
                    changed = true;
                }
                if (drawVec3Control("Scale", tr->scale, 0.02f, 1.0f))
                {
                    tr->scale = { (std::max)(0.05f, tr->scale.x), (std::max)(0.05f, tr->scale.y), (std::max)(0.05f, tr->scale.z) };
                    changed = true;
                }

                std::string parentName = "<World Root>";
                if (tr->parent.isValid() && reg.isAlive(tr->parent))
                    if (const auto* pt = reg.tryGet<ecs::TagComponent>(tr->parent)) parentName = pt->name;
                if (ImGui::BeginCombo("Parent", parentName.c_str()))
                {
                    if (ImGui::Selectable("<World Root>", !tr->parent.isValid())) engine.scene().setParent(sel, ecs::kNullEntity, true);
                    for (const auto cand : reg.entities())
                    {
                        if (cand == sel || engine.scene().isAncestorOf(sel, cand)) continue;
                        const auto* ct = reg.tryGet<ecs::TagComponent>(cand);
                        if (ct && ImGui::Selectable(ct->name.c_str(), tr->parent == cand))
                            engine.scene().setParent(sel, cand, true);
                    }
                    ImGui::EndCombo();
                }

                if (changed)
                {
                    engine.scene().updateWorldTransforms();
                    if (auto* rb = reg.tryGet<ecs::RigidBodyComponent>(sel)) rb->wake();
                }
            }
        }

        // 2. Vessel / Avatar C++ Gameplay Class (Reflected Properties!)
        if (auto* vc = reg.tryGet<ecs::VesselComponent>(sel))
        {
            if (ImGui::CollapsingHeader("C++ Gameplay Class (Vessel / Avatar)", ImGuiTreeNodeFlags_DefaultOpen))
            {
                const auto vessels = ClassRegistry::instance().listByCategory(ClassCategory::Vessel);
                const auto avatars = ClassRegistry::instance().listByCategory(ClassCategory::Avatar);
                if (ImGui::BeginCombo("Class", vc->className.empty() ? "<None>" : vc->className.c_str()))
                {
                    for (const auto* ti : avatars)
                        if (ImGui::Selectable(("[Avatar] " + ti->name).c_str(), vc->className == ti->name))
                            vc->instantiate(ti->name, sel);
                    for (const auto* ti : vessels)
                        if (ImGui::Selectable(("[Vessel] " + ti->name).c_str(), vc->className == ti->name))
                            vc->instantiate(ti->name, sel);
                    ImGui::EndCombo();
                }
                if (vc->instance)
                {
                    if (const auto* ti = ClassRegistry::instance().find(vc->className); ti && !ti->description.empty())
                        ImGui::TextWrapped("%s", ti->description.c_str());
                    ImGui::Separator();
                    drawReflectedProperties(*vc->instance);
                }
            }
        }

        // 3. Skeletal Animator Component
        if (auto* anim = reg.tryGet<ecs::AnimatorComponent>(sel))
        {
            if (ImGui::CollapsingHeader("Skeletal Animator", ImGuiTreeNodeFlags_DefaultOpen))
            {
                const auto clips = engine.assets().listAnimationClipNames();
                if (ImGui::BeginCombo("Active Clip", anim->activeClipName.c_str()))
                {
                    for (const auto& c : clips)
                        if (ImGui::Selectable(c.c_str(), anim->activeClipName == c))
                            anim->playClip(c, 0.22f);
                    ImGui::EndCombo();
                }

                // Quick one-click animation preview pills
                for (usize i = 0; i < clips.size() && i < 5; ++i)
                {
                    if (i > 0) ImGui::SameLine();
                    const bool cur = (anim->activeClipName == clips[i]);
                    if (cur) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.16f, 0.62f, 0.72f, 1.0f));
                    if (ImGui::SmallButton(clips[i].c_str())) anim->playClip(clips[i], 0.20f);
                    if (cur) ImGui::PopStyleColor();
                }

                ImGui::Checkbox("Playing", &anim->playing); ImGui::SameLine();
                ImGui::Checkbox("Loop", &anim->looping); ImGui::SameLine();
                ImGui::Checkbox("Show Bones", &anim->drawSkeleton);
                ImGui::SliderFloat("Playback Speed", &anim->speed, 0.0f, 2.5f, "%.2fx");
                if (const auto* sk = engine.assets().getSkeleton(anim->skeleton))
                    ImGui::TextDisabled("Rig: %s (%zu joints, GPU skinned)", sk->name.c_str(), sk->bones.size());
            }
        }

        // 4. Mesh & PBR Surface Material (with live GPU texture preview!)
        if (auto* mr = reg.tryGet<ecs::MeshRendererComponent>(sel))
        {
            if (ImGui::CollapsingHeader("Mesh & PBR Surface", ImGuiTreeNodeFlags_DefaultOpen))
            {
                const auto meshNames = engine.assets().listMeshNames();
                if (ImGui::BeginCombo("Mesh", mr->meshName.c_str()))
                {
                    for (const auto& mn : meshNames)
                        if (ImGui::Selectable(mn.c_str(), mr->meshName == mn))
                        {
                            mr->meshName = mn;
                            mr->mesh     = engine.assets().findMesh(mn);
                        }
                    ImGui::EndCombo();
                }

                const auto matNames = engine.assets().listMaterialNames();
                Material* mat = engine.assets().getMaterial(mr->material);
                if (ImGui::BeginCombo("Surface", mat ? mat->name.c_str() : mr->materialName.c_str()))
                {
                    for (const auto& mn : matNames)
                        if (ImGui::Selectable(mn.c_str(), mat && mat->name == mn))
                        {
                            mr->materialName = mn;
                            mr->material     = engine.assets().findMaterial(mn);
                            mat = engine.assets().getMaterial(mr->material);
                        }
                    ImGui::EndCombo();
                }

                if (mat)
                {
                    if (ImGui::Button("Make Unique Surface"))
                    {
                        const auto* tag = reg.tryGet<ecs::TagComponent>(sel);
                        const std::string uName = (tag ? tag->name : "Entity") + "_Surf_" + std::to_string(sel.index);
                        mr->material     = engine.assets().cloneMaterial(mr->material, uName);
                        mr->materialName = uName;
                        mat = engine.assets().getMaterial(mr->material);
                    }
                    ImGui::SameLine();
                    if (ImGui::Button("Open in Studio"))
                    {
                        m_editingMaterialName = mat->name;
                        showBottomDock = true;
                        m_requestedBottomTab = 1;
                    }
                }

                ImGui::Checkbox("Visible", &mr->visible); ImGui::SameLine();
                ImGui::Checkbox("Shadows", &mr->castShadows); ImGui::SameLine();
                ImGui::Checkbox("Wireframe", &mr->wireframe);

                if (mat)
                {
                    ImGui::Separator();
                    // Live Albedo + Normal GPU texture thumbnails right in Inspector
                    if (const auto* albT = engine.assets().getTexture(mat->albedoTexture))
                    {
                        ImGui::Image(toImTex(albT), ImVec2(42, 42));
                        ImGui::SameLine();
                    }
                    ImGui::BeginGroup();
                    ImGui::ColorEdit3("Albedo", &mat->baseColor.x);
                    ImGui::SliderFloat("Metallic", &mat->metallic, 0.0f, 1.0f, "%.2f");
                    ImGui::EndGroup();

                    ImGui::SliderFloat("Roughness", &mat->roughness, 0.04f, 1.0f, "%.2f");
                    ImGui::SliderFloat("Clearcoat", &mat->clearcoat, 0.0f, 1.0f, "%.2f");
                    if (mat->clearcoat > 0.01f)
                        ImGui::SliderFloat("Coat Rough", &mat->clearcoatRoughness, 0.04f, 1.0f, "%.2f");
                    ImGui::SliderFloat("Normal Str", &mat->normalStrength, 0.0f, 2.5f, "%.2f");
                    ImGui::ColorEdit3("Emissive", &mat->emissiveColor.x);
                    ImGui::SliderFloat("Emissive Int", &mat->emissiveStrength, 0.0f, 15.0f, "%.2f");
                    ImGui::DragFloat2("UV Tiling", &mat->uvTiling.x, 0.05f, 0.1f, 32.0f, "%.2f");
                }
            }
        }

        // 5. Light
        if (auto* lc = reg.tryGet<ecs::LightComponent>(sel))
        {
            if (ImGui::CollapsingHeader("Light", ImGuiTreeNodeFlags_DefaultOpen))
            {
                ImGui::Checkbox("Enabled", &lc->enabled);
                const char* lTypes[] = { "Directional", "Point", "Spot" };
                int t = static_cast<int>(lc->type);
                if (ImGui::Combo("Type", &t, lTypes, 3)) lc->type = static_cast<ecs::LightType>(t);
                ImGui::ColorEdit3("Color", &lc->color.x);
                ImGui::DragFloat("Intensity", &lc->intensity, 0.25f, 0.0f, 200.0f, "%.2f");
                if (lc->type != ecs::LightType::Directional)
                    ImGui::DragFloat("Range", &lc->range, 0.25f, 0.5f, 100.0f, "%.1f m");
                if (lc->type == ecs::LightType::Spot)
                {
                    ImGui::SliderFloat("Inner Cone", &lc->innerConeDeg, 2.0f, 80.0f, "%.1f deg");
                    ImGui::SliderFloat("Outer Cone", &lc->outerConeDeg, lc->innerConeDeg + 1.0f, 88.0f, "%.1f deg");
                }
            }
        }

        // 6. RigidBody & Collider
        if (auto* rb = reg.tryGet<ecs::RigidBodyComponent>(sel))
        {
            if (ImGui::CollapsingHeader("Physics & Dynamics"))
            {
                const char* bodyTypes[] = { "Static", "Dynamic", "Kinematic" };
                int bt = static_cast<int>(rb->type);
                if (ImGui::Combo("Body Type", &bt, bodyTypes, 3)) { rb->setType(static_cast<ecs::BodyType>(bt)); rb->wake(); }
                if (rb->type == ecs::BodyType::Dynamic)
                {
                    ImGui::Checkbox("Use Gravity", &rb->useGravity); ImGui::SameLine();
                    ImGui::Checkbox("Freeze Rot", &rb->freezeRotation);
                    f32 mass = rb->mass;
                    if (ImGui::DragFloat("Mass (kg)", &mass, 0.2f, 0.05f, 500.0f, "%.2f kg")) rb->setMass(mass);
                    ImGui::SliderFloat("Restitution", &rb->restitution, 0.0f, 1.0f, "%.2f");
                    ImGui::SliderFloat("Friction", &rb->friction, 0.0f, 1.2f, "%.2f");
                    ImGui::TextDisabled("Vel: (%.1f, %.1f, %.1f) | KE: %.1f J",
                        rb->velocity.x, rb->velocity.y, rb->velocity.z, rb->kineticEnergy());
                    if (ImGui::SmallButton("Jump +Y")) { rb->applyImpulse({ 0, 7.5f * rb->mass, 0 }); engine.audio().playEffect(SoundEffect::JumpImpulse, 0.5f); }
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Kick +Z")) { rb->applyImpulse({ 0, 2.5f * rb->mass, 8.0f * rb->mass }); }
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Spin")) { rb->angularVelocity += Vec3{ 3, 6, 2 }; rb->wake(); }
                }
            }
        }

        if (auto* beh = reg.tryGet<ecs::BehaviorComponent>(sel))
        {
            if (ImGui::CollapsingHeader("Procedural Behavior"))
            {
                ImGui::Checkbox("Enabled##Beh", &beh->enabled);
                const char* bTypes[] = { "None", "Spin", "Hover & Bob", "Orbit Origin", "Pendulum", "Pulse Emissive" };
                int bt = static_cast<int>(beh->type);
                if (ImGui::Combo("Mode", &bt, bTypes, 6)) { beh->type = static_cast<ecs::BehaviorType>(bt); beh->anchorInitialized = false; }
                ImGui::DragFloat("Speed", &beh->speed, 0.05f, -10.0f, 10.0f, "%.2f");
                ImGui::DragFloat("Amplitude", &beh->amplitude, 0.05f, 0.0f, 25.0f, "%.2f");
            }
        }

        // 7. Ember HDR Particle VFX Emitter
        if (auto* em = reg.tryGet<ecs::EmberEmitterComponent>(sel))
        {
            if (ImGui::CollapsingHeader("Ember HDR Particle VFX", ImGuiTreeNodeFlags_DefaultOpen))
            {
                ImGui::Checkbox("Emitter Enabled", &em->settings.enabled);
                ImGui::SameLine();
                ImGui::Checkbox("Additive HDR", &em->settings.additiveBlend);
                const char* presets[] = { "Campfire", "Arcane Sparks", "Aether Mist", "Golden Motes", "Dash Shockwave", "Snowfall" };
                int pIdx = static_cast<int>(em->settings.preset);
                if (ImGui::Combo("VFX Preset", &pIdx, presets, 6))
                {
                    em->settings = EmberEmitterSettings::fromPreset(static_cast<EmberPreset>(pIdx));
                }
                ImGui::SliderFloat("Emit Rate/s", &em->settings.emitRate, 0.0f, 150.0f, "%.0f");
                ImGui::SliderFloat("HDR Glow", &em->settings.hdrBoost, 0.5f, 10.0f, "%.1f");
                ImGui::ColorEdit4("Start Color", &em->settings.colorStart.x);
                ImGui::ColorEdit4("End Color",   &em->settings.colorEnd.x);
                if (ImGui::Button("Burst +45 Particles", ImVec2(-1, 22))) em->burst(45);
                ImGui::TextDisabled("Live Particles: %zu / %u", em->particles.size(), em->settings.maxParticles);
            }
        }

        // 8. Conduit Visual Script Graph
        if (auto* cc = reg.tryGet<ecs::ConduitComponent>(sel))
        {
            if (ImGui::CollapsingHeader("Conduit Visual Script", ImGuiTreeNodeFlags_DefaultOpen))
            {
                ImGui::Checkbox("Graph Active", &cc->graph.enabled);
                ImGui::Text("Graph: %s (%zu nodes, %zu wires)",
                    cc->graph.name.c_str(), cc->graph.nodes.size(), cc->graph.links.size());
                if (ImGui::Button("Open in Conduit Graph Canvas", ImVec2(-1, 24)))
                {
                    showBottomDock = true;
                    m_requestedBottomTab = 1;
                }
            }
        }

        // 9. Autonomous AI Navigation Agent
        if (auto* nav = reg.tryGet<ecs::NavAgentComponent>(sel))
        {
            if (ImGui::CollapsingHeader("AI Navigation Agent (A*)"))
            {
                ImGui::Checkbox("Agent Enabled", &nav->enabled);
                ImGui::Checkbox("Loop Patrol", &nav->loopWaypoints);
                ImGui::SliderFloat("Move Speed", &nav->moveSpeed, 0.5f, 12.0f, "%.1f m/s");
                ImGui::TextDisabled("Waypoints: %zu | Active Path Nodes: %zu", nav->waypoints.size(), nav->activePath.size());
            }
        }

        // Add Component Menu
        ImGui::Spacing();
        ImGui::Separator();
        if (ImGui::Button("+ Add Component / Script / VFX", ImVec2(-1, 28)))
            ImGui::OpenPopup("##AddCompPopup");

        if (ImGui::BeginPopup("##AddCompPopup"))
        {
            if (!reg.has<ecs::ConduitComponent>(sel) && ImGui::MenuItem("Conduit Visual Script Graph"))
            {
                ecs::ConduitComponent cc;
                cc.graph = ConduitGraph::createProximityAltarPreset();
                reg.emplace<ecs::ConduitComponent>(sel, std::move(cc));
                showBottomDock = true; m_requestedBottomTab = 1;
            }
            if (!reg.has<ecs::EmberEmitterComponent>(sel) && ImGui::MenuItem("Ember HDR Particle Emitter"))
            {
                ecs::EmberEmitterComponent em;
                em.settings = EmberEmitterSettings::fromPreset(EmberPreset::ArcaneSparks);
                reg.emplace<ecs::EmberEmitterComponent>(sel, std::move(em));
            }
            if (!reg.has<ecs::NavAgentComponent>(sel) && ImGui::MenuItem("AI Navigation Agent (A*)"))
            {
                ecs::NavAgentComponent nav;
                nav.waypoints = { { -6, 0, 4 }, { 6, 0, 4 }, { 6, 0, -4 }, { -6, 0, -4 } };
                reg.emplace<ecs::NavAgentComponent>(sel, std::move(nav));
            }
            ImGui::Separator();
            if (!reg.has<ecs::VesselComponent>(sel) && ImGui::MenuItem("C++ Gameplay Class (Vessel / Avatar)"))
            {
                ecs::VesselComponent vc;
                vc.instantiate("RelicPickupVessel", sel);
                reg.emplace<ecs::VesselComponent>(sel, std::move(vc));
            }
            if (!reg.has<ecs::MotionTrackComponent>(sel) && ImGui::MenuItem("Motion Keyframe Sequencer Track"))
            {
                ecs::MotionTrackComponent mt;
                if (const auto* tr = reg.tryGet<ecs::TransformComponent>(sel))
                {
                    mt.keyframes.push_back({ 0.0f, tr->position, tr->rotation.toEulerDegrees(), tr->scale, {1,1,1,1}, EaseMode::SmoothStep });
                    mt.keyframes.push_back({ 2.0f, tr->position + Vec3{0, 2.0f, 0}, tr->rotation.toEulerDegrees() + Vec3{0, 180, 0}, tr->scale, {1,1,1,1}, EaseMode::SmoothStep });
                    mt.keyframes.push_back({ 4.0f, tr->position, tr->rotation.toEulerDegrees() + Vec3{0, 360, 0}, tr->scale, {1,1,1,1}, EaseMode::SmoothStep });
                }
                reg.emplace<ecs::MotionTrackComponent>(sel, std::move(mt));
                showBottomDock = true;
                m_requestedBottomTab = 5;
            }
            if (!reg.has<ecs::AnimatorComponent>(sel) && ImGui::MenuItem("Skeletal Animator"))
            {
                ecs::AnimatorComponent anim;
                anim.skeleton = engine.assets().findSkeleton("Sentinel_Skeleton");
                anim.skeletonName = "Sentinel_Skeleton";
                reg.emplace<ecs::AnimatorComponent>(sel, anim);
            }
            if (!reg.has<ecs::MeshRendererComponent>(sel) && ImGui::MenuItem("Mesh Renderer"))
            {
                ecs::MeshRendererComponent mr;
                mr.mesh = engine.assets().findMesh("Cube"); mr.material = engine.assets().findMaterial("CobaltCeramic");
                mr.meshName = "Cube"; mr.materialName = "CobaltCeramic";
                reg.emplace<ecs::MeshRendererComponent>(sel, mr);
            }
            if (!reg.has<ecs::LightComponent>(sel) && ImGui::MenuItem("Light"))
                reg.emplace<ecs::LightComponent>(sel);
            if (!reg.has<ecs::RigidBodyComponent>(sel) && ImGui::MenuItem("RigidBody + Collider"))
            {
                reg.emplace<ecs::RigidBodyComponent>(sel);
                if (!reg.has<ecs::ColliderComponent>(sel)) reg.emplace<ecs::ColliderComponent>(sel);
            }
            if (!reg.has<ecs::BehaviorComponent>(sel) && ImGui::MenuItem("Procedural Behavior"))
                reg.emplace<ecs::BehaviorComponent>(sel, ecs::BehaviorComponent{ .type = ecs::BehaviorType::Spin });
            ImGui::EndPopup();
        }

        ImGui::End();
    }

    void EditorUI::drawBottomDock(Engine& engine)
    {
        const ImGuiIO& io = ImGui::GetIO();
        ImGui::SetNextWindowPos(ImVec2(0.0f, io.DisplaySize.y - m_bottomDockH), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(io.DisplaySize.x, m_bottomDockH), ImGuiCond_Always);
        const ImGuiWindowFlags flags = ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize;

        if (ImGui::Begin("Acheron Studio Dock", &showBottomDock, flags))
        {
            if (ImGui::BeginTabBar("##StudioDockTabs"))
            {
                auto tabFlags = [&](i32 idx) -> ImGuiTabItemFlags {
                    return (m_requestedBottomTab == idx) ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
                };

                if (ImGui::BeginTabItem("Asset Vault", nullptr, tabFlags(0)))
                {
                    drawVaultTab(engine);
                    ImGui::EndTabItem();
                }
                if (ImGui::BeginTabItem("Conduit Graph", nullptr, tabFlags(1)))
                {
                    drawConduitGraphTab(engine);
                    ImGui::EndTabItem();
                }
                if (ImGui::BeginTabItem("Prism Shaders", nullptr, tabFlags(2)))
                {
                    drawPrismGraphTab(engine);
                    ImGui::EndTabItem();
                }
                if (ImGui::BeginTabItem("Landscape & Foliage", nullptr, tabFlags(3)))
                {
                    drawLandscapeFoliageTab(engine);
                    ImGui::EndTabItem();
                }
                if (ImGui::BeginTabItem("Surface Studio", nullptr, tabFlags(4)))
                {
                    drawSurfaceStudioTab(engine);
                    ImGui::EndTabItem();
                }
                if (ImGui::BeginTabItem("Sequencer", nullptr, tabFlags(5)))
                {
                    drawSequencerTab(engine);
                    ImGui::EndTabItem();
                }
                if (ImGui::BeginTabItem("C++ Class Forge", nullptr, tabFlags(6)))
                {
                    drawClassForgeTab(engine);
                    ImGui::EndTabItem();
                }
                if (ImGui::BeginTabItem("World & Atmosphere", nullptr, tabFlags(7)))
                {
                    drawEnvironmentTab(engine);
                    ImGui::EndTabItem();
                }
                if (ImGui::BeginTabItem("GPU Telemetry", nullptr, tabFlags(8)))
                {
                    drawProfilerTab(engine);
                    ImGui::EndTabItem();
                }
                if (ImGui::BeginTabItem("Console", nullptr, tabFlags(9)))
                {
                    drawConsoleTab();
                    ImGui::EndTabItem();
                }
                m_requestedBottomTab = -1;
                ImGui::EndTabBar();
            }
        }
        ImGui::End();
    }

    void EditorUI::drawVaultTab(Engine& engine)
    {
        ImGui::Columns(3, "##VaultCols", true);

        // Col 1: Meshes & Animated Rigs
        ImGui::PushFont(m_fontBold);
        ImGui::TextColored(ImVec4(0.96f, 0.58f, 0.18f, 1.0f), "Meshes & Characters (Spawn)");
        ImGui::PopFont();
        ImGui::BeginChild("##MeshVault", ImVec2(0, 0), false);
        const auto meshes = engine.assets().listMeshNames();
        for (usize i = 0; i < meshes.size(); ++i)
        {
            if (i > 0 && (i % 3) != 0) ImGui::SameLine();
            const bool isChar  = (meshes[i] == "Sentinel_Character" || meshes[i] == "Aether_Golem");
            const bool isWorld = (meshes[i] == "AncientColumn" || meshes[i] == "RuinedArch" || meshes[i] == "RunicObelisk" ||
                                  meshes[i] == "OakTree" || meshes[i] == "PineTree" || meshes[i] == "SculptedBoulder" ||
                                  meshes[i] == "BrazierStand" || meshes[i] == "AetherCrystalCluster" || meshes[i] == "RelicArtifact" ||
                                  meshes[i] == "GrassTuft");
            if (isChar)       ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.14f, 0.44f, 0.56f, 1.0f));
            else if (isWorld) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.22f, 0.32f, 0.24f, 1.0f));
            if (ImGui::Button(meshes[i].c_str(), ImVec2(138, 30)))
            {
                engine.pushUndoSnapshot();
                const Vec3 spawnPos = engine.camera().position() + engine.camera().forward() * 6.5f;
                const f32 gy = engine.scene().sampleGroundHeight(spawnPos.x, spawnPos.z);
                ecs::EntityId e{};
                if (meshes[i] == "Sentinel_Character")
                {
                    e = engine.scene().spawnCharacter(engine.assets(), "Sentinel_Actor", { spawnPos.x, gy, spawnPos.z }, "SentinelAvatar", "Idle");
                    engine.scene().updateAnimations(0.0f, engine.assets(), false);
                }
                else if (meshes[i] == "Aether_Golem")
                {
                    e = engine.scene().spawnGolem(engine.assets(), "Aether_Golem", { spawnPos.x, gy, spawnPos.z },
                        { { spawnPos.x - 4.0f, gy, spawnPos.z }, { spawnPos.x + 4.0f, gy, spawnPos.z } });
                    engine.scene().updateAnimations(0.0f, engine.assets(), false);
                }
                else if (isWorld)
                {
                    e = engine.scene().spawnWorldProp(engine.assets(), meshes[i], meshes[i], { spawnPos.x, gy, spawnPos.z });
                }
                else
                {
                    const auto col = (meshes[i] == "Sphere") ? ecs::ColliderShape::Sphere
                                   : (meshes[i] == "Capsule") ? ecs::ColliderShape::Capsule : ecs::ColliderShape::Box;
                    const auto body = (meshes[i] == "Plane" || meshes[i] == "Terrain" || meshes[i] == "CitadelLandscape" || meshes[i] == "WaterSurface")
                                    ? ecs::BodyType::Static : ecs::BodyType::Dynamic;
                    e = engine.scene().spawnPrimitive(engine.assets(), meshes[i], meshes[i], "ObsidianHex", spawnPos, Vec3::one(), body, 2.5f, col);
                }
                engine.scene().updateWorldTransforms();
                engine.setSelectedEntity(e);
                engine.audio().playEffect(SoundEffect::UiClick, 0.4f);
            }
            if (isChar || isWorld) ImGui::PopStyleColor();
        }
        ImGui::EndChild();

        // Col 2: Live GPU Texture Thumbnails
        ImGui::NextColumn();
        ImGui::PushFont(m_fontBold);
        ImGui::TextColored(ImVec4(0.18f, 0.86f, 0.96f, 1.0f), "Live GPU Textures (Click to Apply Albedo)");
        ImGui::PopFont();
        ImGui::BeginChild("##TexVault", ImVec2(0, 0), false);
        const auto texNames = engine.assets().listTextureNames();
        int shown = 0;
        for (const auto& tn : texNames)
        {
            if (tn == "White" || tn == "FlatNormal" || tn.ends_with("_MR")) continue;
            const auto h = engine.assets().findTexture(tn);
            const auto* t = engine.assets().getTexture(h);
            if (!t) continue;
            if (shown > 0 && (shown % 5) != 0) ImGui::SameLine();
            ImGui::BeginGroup();
            if (ImGui::ImageButton(tn.c_str(), toImTex(t), ImVec2(56, 56)))
            {
                if (engine.selectedEntity().isValid())
                {
                    if (auto* mr = engine.scene().registry().tryGet<ecs::MeshRendererComponent>(engine.selectedEntity()))
                    {
                        if (Material* mat = engine.assets().getMaterial(mr->material))
                        {
                            if (tn.ends_with("_Normal")) { mat->normalTexture = h; mat->normalTexName = tn; }
                            else { mat->albedoTexture = h; mat->albedoTexName = tn; }
                        }
                    }
                }
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s (%ux%u)", tn.c_str(), t->extent().width, t->extent().height);
            std::string shortLbl = tn.size() > 9 ? tn.substr(0, 9) : tn;
            ImGui::TextDisabled("%s", shortLbl.c_str());
            ImGui::EndGroup();
            ++shown;
        }
        ImGui::EndChild();

        // Col 3: PBR Materials & C++ Classes
        ImGui::NextColumn();
        ImGui::PushFont(m_fontBold);
        ImGui::TextColored(ImVec4(0.55f, 0.92f, 0.58f, 1.0f), "PBR Surfaces (Apply to Selected)");
        ImGui::PopFont();
        ImGui::BeginChild("##MatVault", ImVec2(0, 0), false);
        const auto mats = engine.assets().listMaterialNames();
        for (usize i = 0; i < mats.size(); ++i)
        {
            if (i > 0 && (i % 3) != 0) ImGui::SameLine();
            const auto h = engine.assets().findMaterial(mats[i]);
            const auto* m = engine.assets().getMaterial(h);
            if (m)
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(
                    m->baseColor.x * 0.42f + 0.11f, m->baseColor.y * 0.42f + 0.11f, m->baseColor.z * 0.42f + 0.11f, 1.0f));
            if (ImGui::Button(mats[i].c_str(), ImVec2(142, 30)))
            {
                m_editingMaterialName = mats[i];
                if (engine.selectedEntity().isValid())
                {
                    if (auto* mr = engine.scene().registry().tryGet<ecs::MeshRendererComponent>(engine.selectedEntity()))
                    {
                        mr->material     = h;
                        mr->materialName = mats[i];
                        engine.audio().playEffect(SoundEffect::UiClick, 0.4f);
                    }
                }
            }
            if (m) ImGui::PopStyleColor();
        }
        ImGui::EndChild();
        ImGui::Columns(1);
    }

    void EditorUI::drawSurfaceStudioTab(Engine& engine)
    {
        ImGui::Columns(2, "##SurfaceStudioCols", true);

        // Left: PBR Material Creator & Editor
        ImGui::PushFont(m_fontBold);
        ImGui::TextColored(ImVec4(0.96f, 0.58f, 0.18f, 1.0f), "PBR Surface Material Editor");
        ImGui::PopFont();

        const auto matNames = engine.assets().listMaterialNames();
        ImGui::SetNextItemWidth(200.0f);
        if (ImGui::BeginCombo("Surface##Ed", m_editingMaterialName.c_str()))
        {
            for (const auto& mn : matNames)
                if (ImGui::Selectable(mn.c_str(), m_editingMaterialName == mn)) m_editingMaterialName = mn;
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(140.0f);
        ImGui::InputText("##NewMatName", m_newMatName, sizeof(m_newMatName));
        ImGui::SameLine();
        if (ImGui::Button("+ New Surface") && m_newMatName[0] != '\0')
        {
            Material m{};
            m.name = m_newMatName;
            m.baseColor = { 0.25f, 0.65f, 0.95f, 1.0f };
            m.metallic = 0.2f; m.roughness = 0.25f; m.clearcoat = 0.6f;
            engine.assets().createMaterial(m);
            m_editingMaterialName = m_newMatName;
        }

        if (Material* mat = engine.assets().getMaterial(engine.assets().findMaterial(m_editingMaterialName)))
        {
            ImGui::ColorEdit3("Base Color##SS", &mat->baseColor.x);
            ImGui::SliderFloat("Metallic##SS", &mat->metallic, 0.0f, 1.0f, "%.2f");
            ImGui::SliderFloat("Roughness##SS", &mat->roughness, 0.04f, 1.0f, "%.2f");
            ImGui::SliderFloat("Clearcoat##SS", &mat->clearcoat, 0.0f, 1.0f, "%.2f");
            ImGui::ColorEdit3("Emissive##SS", &mat->emissiveColor.x);
            ImGui::SliderFloat("Emissive Int##SS", &mat->emissiveStrength, 0.0f, 15.0f, "%.2f");
        }

        // Right: Live Procedural PBR Texture Baker
        ImGui::NextColumn();
        ImGui::PushFont(m_fontBold);
        ImGui::TextColored(ImVec4(0.18f, 0.86f, 0.96f, 1.0f), "Live Procedural PBR Texture Baker");
        ImGui::PopFont();
        ImGui::SameLine(0, 14);
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.14f, 0.56f, 0.36f, 1.0f));
        if (ImGui::SmallButton("Bake to GPU & Apply"))
        {
            m_texRecipe.name = m_recipeNameBuf[0] ? m_recipeNameBuf : "BakedTex";
            auto [hAlb, hNorm] = engine.assets().bakeProceduralTexture(m_texRecipe);
            if (Material* mat = engine.assets().getMaterial(engine.assets().findMaterial(m_editingMaterialName)))
            {
                mat->albedoTexture = hAlb;  mat->albedoTexName = m_texRecipe.name + "_Albedo";
                mat->normalTexture = hNorm; mat->normalTexName = m_texRecipe.name + "_Normal";
            }
            engine.audio().playEffect(SoundEffect::UiClick, 0.55f);
        }
        ImGui::PopStyleColor();

        ImGui::SetNextItemWidth(145.0f);
        ImGui::InputText("Name##Tex", m_recipeNameBuf, sizeof(m_recipeNameBuf));
        ImGui::SameLine();
        const char* patNames[] = { "StudioGrid", "Brick", "BrushedMetal", "CarbonFiber", "WoodPlanks",
                                   "MarbleVeins", "HexTechPanel", "Checkerboard", "PlasmaMarble" };
        int pat = static_cast<int>(m_texRecipe.pattern);
        ImGui::SetNextItemWidth(145.0f);
        if (ImGui::Combo("Pattern", &pat, patNames, 9)) m_texRecipe.pattern = static_cast<ProceduralTexturePattern>(pat);

        ImGui::ColorEdit3("Primary Color", &m_texRecipe.primaryColor.x);
        ImGui::ColorEdit3("Accent Color",  &m_texRecipe.secondaryColor.x);
        ImGui::SetNextItemWidth(150.0f);
        ImGui::SliderFloat("Scale", &m_texRecipe.scale, 1.0f, 12.0f, "%.1f");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(150.0f);
        ImGui::SliderFloat("Bump",  &m_texRecipe.bumpStrength, 0.2f, 8.0f, "%.1f");

        ImGui::Columns(1);
    }

    void EditorUI::drawSequencerTab(Engine& engine)
    {
        const auto sel = engine.selectedEntity();
        auto& reg = engine.scene().registry();
        if (!sel.isValid() || !reg.isAlive(sel))
        {
            ImGui::TextDisabled("Select any entity (e.g., 'Sequenced_Drone') to edit its Motion Keyframe Timeline.");
            return;
        }

        auto* mt = reg.tryGet<ecs::MotionTrackComponent>(sel);
        const auto* tag = reg.tryGet<ecs::TagComponent>(sel);
        if (!mt)
        {
            ImGui::Text("Entity '%s' has no Motion Sequencer Track.", tag ? tag->name.c_str() : "Entity");
            if (ImGui::Button("+ Create Motion Keyframe Track", ImVec2(240, 30)))
            {
                ecs::MotionTrackComponent track;
                if (const auto* tr = reg.tryGet<ecs::TransformComponent>(sel))
                {
                    track.keyframes.push_back({ 0.0f, tr->position, tr->rotation.toEulerDegrees(), tr->scale, {1,1,1,1}, EaseMode::SmoothStep });
                    track.keyframes.push_back({ 2.0f, tr->position + Vec3{0, 2.0f, 0}, tr->rotation.toEulerDegrees() + Vec3{0, 180, 0}, tr->scale, {1,1,1,1}, EaseMode::SmoothStep });
                    track.keyframes.push_back({ 4.0f, tr->position, tr->rotation.toEulerDegrees() + Vec3{0, 360, 0}, tr->scale, {1,1,1,1}, EaseMode::SmoothStep });
                }
                reg.emplace<ecs::MotionTrackComponent>(sel, std::move(track));
            }
            return;
        }

        // Transport Controls
        ImGui::PushFont(m_fontBold);
        ImGui::TextColored(ImVec4(0.18f, 0.86f, 0.96f, 1.0f), "Track: %s", tag ? tag->name.c_str() : "Entity");
        ImGui::PopFont();
        ImGui::SameLine(0, 14);
        if (ImGui::Button(mt->playing ? "Pause" : "Play")) mt->playing = !mt->playing;
        ImGui::SameLine();
        ImGui::Checkbox("Loop", &mt->looping);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(90); ImGui::DragFloat("Duration", &mt->duration, 0.1f, 0.5f, 60.0f, "%.1fs");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(160);
        if (ImGui::SliderFloat("Playhead", &mt->currentTime, 0.0f, mt->duration, "%.2fs"))
        {
            engine.scene().updateAnimations(0.0f, engine.assets(), true);
            engine.scene().updateWorldTransforms();
        }
        ImGui::SameLine();
        if (ImGui::Button("+ Keyframe at Current Transform"))
        {
            if (const auto* tr = reg.tryGet<ecs::TransformComponent>(sel))
            {
                mt->keyframes.push_back({ mt->currentTime, tr->position, tr->rotation.toEulerDegrees(), tr->scale, {1,1,1,1}, EaseMode::SmoothStep });
                std::sort(mt->keyframes.begin(), mt->keyframes.end(),
                    [](const MotionKeyframe& a, const MotionKeyframe& b) { return a.time < b.time; });
            }
        }

        // Visual Interactive Timeline Canvas (ImDrawList ruler, diamond keyframes, draggable playhead)
        const ImVec2 canvasPos  = ImGui::GetCursorScreenPos();
        const ImVec2 canvasSize = ImVec2(ImGui::GetContentRegionAvail().x, 94.0f);
        ImDrawList* dl = ImGui::GetWindowDrawList();

        dl->AddRectFilled(canvasPos, ImVec2(canvasPos.x + canvasSize.x, canvasPos.y + canvasSize.y), IM_COL32(14, 17, 23, 255), 6.0f);
        dl->AddRect(canvasPos, ImVec2(canvasPos.x + canvasSize.x, canvasPos.y + canvasSize.y), IM_COL32(48, 56, 74, 255), 6.0f);

        // Time ruler ticks
        const f32 dur = (std::max)(0.5f, mt->duration);
        const int numTicks = (std::min)(20, static_cast<int>(std::ceil(dur * 2.0f)));
        for (int i = 0; i <= numTicks; ++i)
        {
            const f32 t = (static_cast<f32>(i) / static_cast<f32>(numTicks)) * dur;
            const f32 x = canvasPos.x + 12.0f + (t / dur) * (canvasSize.x - 24.0f);
            dl->AddLine(ImVec2(x, canvasPos.y), ImVec2(x, canvasPos.y + canvasSize.y), IM_COL32(34, 40, 52, 200));
            const std::string lbl = std::format("{:.1f}s", t);
            dl->AddText(ImVec2(x + 3.0f, canvasPos.y + 4.0f), IM_COL32(130, 145, 168, 220), lbl.c_str());
        }

        // Track lanes
        const f32 laneY = canvasPos.y + 52.0f;
        dl->AddLine(ImVec2(canvasPos.x + 12.0f, laneY), ImVec2(canvasPos.x + canvasSize.x - 12.0f, laneY), IM_COL32(62, 168, 198, 160), 2.0f);

        // Draw diamond keyframe markers
        for (usize i = 0; i < mt->keyframes.size(); ++i)
        {
            const f32 kx = canvasPos.x + 12.0f + std::clamp(mt->keyframes[i].time / dur, 0.0f, 1.0f) * (canvasSize.x - 24.0f);
            const ImU32 col = (static_cast<i32>(i) == m_selectedKeyframe) ? IM_COL32(46, 232, 250, 255) : IM_COL32(248, 152, 38, 255);
            dl->AddQuadFilled(ImVec2(kx, laneY - 8), ImVec2(kx + 8, laneY), ImVec2(kx, laneY + 8), ImVec2(kx - 8, laneY), col);
        }

        // Red Playhead needle
        const f32 px = canvasPos.x + 12.0f + std::clamp(mt->currentTime / dur, 0.0f, 1.0f) * (canvasSize.x - 24.0f);
        dl->AddLine(ImVec2(px, canvasPos.y), ImVec2(px, canvasPos.y + canvasSize.y), IM_COL32(246, 72, 72, 255), 2.0f);
        dl->AddTriangleFilled(ImVec2(px - 6, canvasPos.y), ImVec2(px + 6, canvasPos.y), ImVec2(px, canvasPos.y + 9), IM_COL32(246, 72, 72, 255));

        ImGui::InvisibleButton("##TimelineCanvas", canvasSize);
        if (ImGui::IsItemActive() || (ImGui::IsItemHovered() && ImGui::IsMouseClicked(0)))
        {
            const f32 mx = ImGui::GetIO().MousePos.x;
            const f32 norm = std::clamp((mx - (canvasPos.x + 12.0f)) / (std::max)(1.0f, canvasSize.x - 24.0f), 0.0f, 1.0f);
            mt->currentTime = norm * dur;
            mt->playing = false;
            engine.scene().updateAnimations(0.0f, engine.assets(), true);
            engine.scene().updateWorldTransforms();
        }
    }

    void EditorUI::drawClassForgeTab(Engine& /*engine*/)
    {
        ImGui::Columns(2, "##ForgeCols", true);

        ImGui::PushFont(m_fontBold);
        ImGui::TextColored(ImVec4(0.96f, 0.58f, 0.18f, 1.0f), "C++ Class Forge — Derive Engine Gameplay Classes");
        ImGui::PopFont();

        const char* baseClasses[] = { "Vessel (Entity Controller)", "Avatar (Playable Character)", "RealmDirective (Game Rules)" };
        ImGui::SetNextItemWidth(230);
        ImGui::Combo("Base Class", &m_forgeBaseIndex, baseClasses, 3);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(200);
        ImGui::InputText("New Class Name", m_forgeClassName, sizeof(m_forgeClassName));

        ImGui::TextDisabled("Reflected Properties (automatically exposed in Inspector & serialized):");
        for (usize i = 0; i < m_forgeProps.size(); ++i)
        {
            ImGui::PushID(static_cast<int>(i));
            char nBuf[48]{}, dBuf[48]{};
            strncpy_s(nBuf, m_forgeProps[i].name.c_str(), sizeof(nBuf) - 1);
            strncpy_s(dBuf, m_forgeProps[i].defaultValue.c_str(), sizeof(dBuf) - 1);
            ImGui::SetNextItemWidth(130);
            if (ImGui::InputText("##PName", nBuf, sizeof(nBuf))) { m_forgeProps[i].name = nBuf; m_forgeProps[i].displayName = nBuf; }
            ImGui::SameLine();
            const char* pTypes[] = { "Bool", "Int", "Float", "Vec3", "Color3", "String" };
            int pt = static_cast<int>(m_forgeProps[i].type);
            ImGui::SetNextItemWidth(85);
            if (ImGui::Combo("##PType", &pt, pTypes, 6)) m_forgeProps[i].type = static_cast<PropertyType>(pt);
            ImGui::SameLine();
            ImGui::SetNextItemWidth(140);
            if (ImGui::InputText("##PDef", dBuf, sizeof(dBuf))) m_forgeProps[i].defaultValue = dBuf;
            ImGui::SameLine();
            if (ImGui::SmallButton("X")) { m_forgeProps.erase(m_forgeProps.begin() + static_cast<std::ptrdiff_t>(i)); ImGui::PopID(); break; }
            ImGui::PopID();
        }

        if (ImGui::SmallButton("+ Add Property"))
            m_forgeProps.push_back({ "customValue", "Custom Value", PropertyType::Float, "1.0f" });
        ImGui::SameLine(0, 12);
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.14f, 0.56f, 0.36f, 1.0f));
        if (ImGui::Button("Forge .h & .cpp into Sandbox/GameClasses/"))
        {
            const char* baseName = (m_forgeBaseIndex == 1) ? "Avatar" : (m_forgeBaseIndex == 2 ? "RealmDirective" : "Vessel");
            const ClassCategory cat = (m_forgeBaseIndex == 1) ? ClassCategory::Avatar
                                    : (m_forgeBaseIndex == 2 ? ClassCategory::RealmDirective : ClassCategory::Vessel);
            auto res = ClassForge::generateClassFiles("Sandbox/GameClasses", m_forgeClassName, baseName, cat, m_forgeProps);
            if (res)
            {
                m_forgeStatusOk  = true;
                m_forgeStatusMsg = "Generated: " + res->first + " & " + res->second + " (Rebuild CMake to register!)";
            }
            else
            {
                m_forgeStatusOk  = false;
                m_forgeStatusMsg = res.error();
            }
        }
        ImGui::PopStyleColor();

        if (!m_forgeStatusMsg.empty())
        {
            ImGui::TextColored(m_forgeStatusOk ? ImVec4(0.32f, 0.94f, 0.54f, 1.0f) : ImVec4(1.0f, 0.35f, 0.35f, 1.0f),
                "%s", m_forgeStatusMsg.c_str());
        }

        // Right Column: Live Registered Class Browser
        ImGui::NextColumn();
        ImGui::PushFont(m_fontBold);
        ImGui::TextColored(ImVec4(0.18f, 0.86f, 0.96f, 1.0f), "Registered Engine & User C++ Classes");
        ImGui::PopFont();
        ImGui::BeginChild("##ClassRegList", ImVec2(0, 0), true);
        ImGui::PushFont(m_fontMono);
        for (const auto* ti : ClassRegistry::instance().listAll())
        {
            const char* tag = (ti->category == ClassCategory::Avatar) ? "AVATAR   "
                            : (ti->category == ClassCategory::RealmDirective) ? "DIRECTIVE" : "VESSEL   ";
            ImGui::TextColored(ImVec4(0.96f, 0.62f, 0.22f, 1.0f), "[%s]", tag);
            ImGui::SameLine();
            ImGui::Text("%s : %s (%zu props)", ti->name.c_str(), ti->baseName.c_str(), ti->properties.size());
        }
        ImGui::PopFont();
        ImGui::EndChild();
        ImGui::Columns(1);
    }

    void EditorUI::drawEnvironmentTab(Engine& engine)
    {
        auto& env = engine.scene().environment();
        auto& rs  = engine.renderer().settings();

        ImGui::Columns(3, "##EnvCols", true);
        ImGui::PushFont(m_fontBold); ImGui::TextColored(ImVec4(1.0f, 0.78f, 0.30f, 1.0f), "Sun, Volumetric Clouds & Wind"); ImGui::PopFont();
        ImGui::SliderFloat("Sun Azimuth", &env.sunAzimuthDeg, -180.0f, 180.0f, "%.1f deg");
        ImGui::SliderFloat("Sun Elevation", &env.sunElevationDeg, 2.0f, 88.0f, "%.1f deg");
        ImGui::SliderFloat("Sun Intensity", &env.sunIntensity, 0.0f, 12.0f, "%.2f");
        ImGui::SliderFloat("Cloud Cover", &env.cloudCoverage, 0.0f, 1.0f, "%.2f");
        ImGui::SliderFloat("Wind Force", &env.windStrength, 0.0f, 3.0f, "%.2f");
        ImGui::SliderFloat("Fog Density", &env.fogDensity, 0.0f, 0.05f, "%.4f");

        ImGui::NextColumn();
        ImGui::PushFont(m_fontBold); ImGui::TextColored(ImVec4(0.18f, 0.86f, 0.96f, 1.0f), "GTAO, God-Rays, DoF & Grading"); ImGui::PopFont();
        const char* tmNames[] = { "ACES Filmic", "AgX", "Reinhard", "Raw Linear" };
        int tm = static_cast<int>(rs.tonemapMode);
        if (ImGui::Combo("Tonemapper", &tm, tmNames, 4)) rs.tonemapMode = static_cast<TonemapMode>(tm);
        ImGui::Checkbox("GTAO", &rs.ssaoEnabled); ImGui::SameLine();
        ImGui::Checkbox("God-Rays", &rs.godRaysEnabled); ImGui::SameLine();
        ImGui::Checkbox("FXAA", &rs.fxaaEnabled); ImGui::SameLine();
        ImGui::Checkbox("Bloom", &rs.bloomEnabled);
        ImGui::SliderFloat("GTAO Strength", &rs.ssaoIntensity, 0.0f, 1.5f, "%.2f");
        ImGui::SliderFloat("Sun Shafts", &rs.godRayIntensity, 0.0f, 1.2f, "%.2f");
        ImGui::SliderFloat("Bokeh DoF", &rs.dofStrength, 0.0f, 1.0f, "%.2f");
        ImGui::SliderFloat("Color Temp", &rs.colorTemperature, -1.0f, 1.0f, "%.2f");

        ImGui::NextColumn();
        ImGui::PushFont(m_fontBold); ImGui::TextColored(ImVec4(0.45f, 0.92f, 0.55f, 1.0f), "CSM Shadows, Exposure & Audio"); ImGui::PopFont();
        ImGui::Checkbox("4-Cascade CSM Shadows", &env.shadowsEnabled);
        ImGui::SliderFloat("Exposure", &rs.exposure, 0.3f, 3.0f, "%.2f");
        ImGui::SliderFloat("Bloom Int", &rs.bloomIntensity, 0.0f, 1.5f, "%.2f");
        ImGui::SliderFloat("Water Level", &env.waterLevel, -6.0f, 6.0f, "%.2f m");
        ImGui::SliderFloat("Gravity Y", &env.gravity.y, -25.0f, 5.0f, "%.2f m/s2");
        f32 vol = engine.audio().masterVolume();
        if (ImGui::SliderFloat("Master Audio", &vol, 0.0f, 1.0f, "%.2f")) engine.audio().setMasterVolume(vol);
        ImGui::Columns(1);
    }

    void EditorUI::drawProfilerTab(Engine& engine)
    {
        const auto& prof  = Profiler::instance();
        const auto& stats = engine.renderer().stats();
        const auto& pStat = engine.physics().stats();
        const auto& ai    = engine.device().adapterInfo();

        ImGui::Columns(3, "##ProfCols", true);
        const auto& hist = engine.timer().frameTimeHistory();
        ImGui::Text("Frame: %.2f ms  (%.0f FPS)", engine.timer().frameTimeMs(), engine.timer().fps());
        ImGui::PlotLines("##FtPlot", hist.data(), static_cast<int>(hist.size()),
            static_cast<int>(engine.timer().historyOffset()), nullptr, 0.0f, 33.3f, ImVec2(-1, 88));
        ImGui::TextDisabled("%s (%llu MB VRAM, %s)", ai.name.c_str(), ai.dedicatedVramMB, ai.maxShaderModel.c_str());
        ImGui::TextDisabled("D3D12 Validation Errors: %u", engine.device().totalValidationErrors());

        ImGui::NextColumn();
        ImGui::PushFont(m_fontBold);
        ImGui::TextColored(ImVec4(0.18f, 0.86f, 0.96f, 1.0f), "Hardware GPU Passes (%.3f ms)", prof.lastTotalGpuMs());
        ImGui::PopFont();
        const f32 maxMs = (std::max)(0.25f, prof.lastTotalGpuMs());
        for (const auto& s : prof.lastGpuSamples())
        {
            const std::string ov = std::format("{}: {:.3f} ms", s.name, s.durationMs);
            ImGui::ProgressBar(std::clamp(s.durationMs / maxMs, 0.0f, 1.0f), ImVec2(-1, 18), ov.c_str());
        }

        ImGui::NextColumn();
        ImGui::PushFont(m_fontBold);
        ImGui::TextColored(ImVec4(0.96f, 0.58f, 0.18f, 1.0f), "Render & Simulation Telemetry");
        ImGui::PopFont();
        ImGui::Text("Draw Calls      : %u (CSM Shadow: %u)", stats.drawCalls, stats.shadowDrawCalls);
        ImGui::Text("Triangles       : %u (Culled: %u)", stats.triangles, stats.culledObjects);
        ImGui::Text("Dynamic Lights  : %u | Ember Particles: %u", stats.activeLights, stats.activeParticles);
        ImGui::Text("Upload Ring     : %.1f KB / frame", static_cast<f32>(stats.uploadRingUsedBytes) / 1024.0f);
        ImGui::Text("Physics Bodies  : %u active, %u sleeping (%u contacts)",
            pStat.activeBodies, pStat.sleepingBodies, pStat.contactCount);
        ImGui::Text("Worker Threads  : %u", engine.jobs().workerCount());
        ImGui::Columns(1);
    }

    void EditorUI::drawConsoleTab()
    {
        if (ImGui::Button("Clear")) Logger::instance().clear();
        ImGui::SameLine(); ImGui::Checkbox("Auto-Scroll", &m_autoScrollConsole);
        ImGui::SameLine(); ImGui::SetNextItemWidth(240.0f);
        ImGui::InputTextWithHint("##ConFilter", "Search logs...", m_consoleFilter, sizeof(m_consoleFilter));
        ImGui::SameLine();
        ImGui::TextDisabled("Warnings: %llu  Errors: %llu", Logger::instance().getWarningCount(), Logger::instance().getErrorCount());
        ImGui::Separator();

        ImGui::BeginChild("##ConsoleScroll", ImVec2(0, 0), false, ImGuiWindowFlags_HorizontalScrollbar);
        ImGui::PushFont(m_fontMono);
        for (const auto& e : Logger::instance().getEntriesCopy())
        {
            if (m_consoleFilter[0] != '\0' && e.message.find(m_consoleFilter) == std::string::npos &&
                e.category.find(m_consoleFilter) == std::string::npos) continue;

            ImVec4 col(0.84f, 0.88f, 0.94f, 1.0f);
            if (e.level == LogLevel::Warning)    col = ImVec4(1.0f, 0.82f, 0.28f, 1.0f);
            else if (e.level >= LogLevel::Error) col = ImVec4(1.0f, 0.36f, 0.34f, 1.0f);
            ImGui::TextColored(col, "[%s] [%s] %s", e.timestamp.c_str(), e.category.c_str(), e.message.c_str());
        }
        ImGui::PopFont();
        if (m_autoScrollConsole && ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 20.0f) ImGui::SetScrollHereY(1.0f);
        ImGui::EndChild();
    }

    void EditorUI::drawViewportHud(Engine& engine)
    {
        const f32 leftX = (!minimalUiMode && showHierarchy) ? (m_leftPanelW + 12.0f) : 12.0f;
        const f32 topY  = ImGui::GetFrameHeight() + 52.0f;

        ImGui::SetNextWindowPos(ImVec2(leftX, topY), ImGuiCond_Always);
        ImGui::SetNextWindowBgAlpha(0.62f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 6.0f);
        const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                       ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
                                       ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoInputs;
        if (ImGui::Begin("##ViewportHud", nullptr, flags))
        {
            const auto& st = engine.renderer().stats();
            ImGui::PushFont(m_fontBold);
            ImGui::TextColored(ImVec4(0.98f, 0.58f, 0.16f, 1.0f), "ACHERON 4.0 DX12");
            ImGui::PopFont();
            ImGui::SameLine();
            ImGui::Text("| %.0f FPS | GPU %.2f ms | %u tris | %u draws | %u VFX",
                engine.timer().fps(), Profiler::instance().lastTotalGpuMs(), st.triangles, st.drawCalls, st.activeParticles);
            ImGui::TextDisabled("RMB+WASD: Fly | Play: WASD+Space+E(Dash)+F(Slash)+V(Cam) | Landscape/Foliage/Conduit/Prism");
        }
        ImGui::End();
        ImGui::PopStyleVar();
    }

    void EditorUI::drawPlayModeHud(Engine& engine)
    {
        const auto* dir = engine.scene().directive();
        if (!dir) return;
        const auto& hud = dir->hudState();
        const ImGuiIO& io = ImGui::GetIO();

        const f32 leftEdge  = (!minimalUiMode && showHierarchy) ? m_leftPanelW : 0.0f;
        const f32 rightEdge = (!minimalUiMode && showInspector) ? (io.DisplaySize.x - m_rightPanelW) : io.DisplaySize.x;
        const f32 centerX   = (leftEdge + rightEdge) * 0.5f;
        const f32 topY      = ImGui::GetFrameHeight() + 54.0f;

        ImGui::SetNextWindowPos(ImVec2(centerX, topY), ImGuiCond_Always, ImVec2(0.5f, 0.0f));
        ImGui::SetNextWindowBgAlpha(0.76f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 8.0f);
        const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                       ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoInputs;
        if (ImGui::Begin("##PlayHud", nullptr, flags))
        {
            ImGui::PushFont(m_fontBold);
            ImGui::TextColored(ImVec4(0.18f, 0.90f, 0.98f, 1.0f), "%s", hud.directiveTitle.c_str());
            ImGui::PopFont();
            if (hud.showScore || hud.showTimer)
            {
                ImGui::SameLine(0, 18);
                if (hud.showScore)
                    ImGui::TextColored(ImVec4(0.98f, 0.70f, 0.22f, 1.0f), "SCORE: %d / %d", hud.score, hud.targetScore);
                if (hud.showScore && hud.showTimer) ImGui::SameLine(0, 14);
                if (hud.showTimer)
                    ImGui::Text("TIME: %.1fs", hud.timeRemaining);
            }
            if (!hud.objectiveText.empty())
                ImGui::TextDisabled("%s", hud.objectiveText.c_str());
        }
        ImGui::End();

        if (hud.bannerTimer > 0.0f && !hud.bannerText.empty())
        {
            ImGui::SetNextWindowPos(ImVec2(centerX, topY + 72.0f), ImGuiCond_Always, ImVec2(0.5f, 0.0f));
            ImGui::SetNextWindowBgAlpha(0.84f);
            if (ImGui::Begin("##PlayBanner", nullptr, flags))
            {
                ImGui::PushFont(m_fontBold);
                ImGui::TextColored(ImVec4(1.0f, 0.78f, 0.24f, 1.0f), "  %s  ", hud.bannerText.c_str());
                ImGui::PopFont();
            }
            ImGui::End();
        }
        ImGui::PopStyleVar();
    }
}
