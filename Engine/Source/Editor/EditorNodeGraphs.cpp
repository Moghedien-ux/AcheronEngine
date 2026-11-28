#include <Acheron/Editor/EditorUI.h>
#include <Acheron/Application/Engine.h>
#include <Acheron/ECS/Components.h>
#include <Acheron/Scripting/ConduitGraph.h>
#include <Acheron/Shaders/PrismGraph.h>
#include <imgui.h>
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace acheron
{
    namespace
    {
        void drawTechnicalGrid(ImDrawList* dl, ImVec2 origin, ImVec2 size, Vec2 pan)
        {
            dl->AddRectFilled(origin, ImVec2(origin.x + size.x, origin.y + size.y), IM_COL32(13, 16, 22, 255));
            const f32 step = 28.0f;
            const ImU32 minorCol = IM_COL32(28, 34, 46, 170);
            const ImU32 majorCol = IM_COL32(42, 52, 70, 210);

            const f32 offX = std::fmod(pan.x, step);
            const f32 offY = std::fmod(pan.y, step);
            int idx = 0;
            for (f32 x = offX; x < size.x; x += step, ++idx)
                dl->AddLine(ImVec2(origin.x + x, origin.y), ImVec2(origin.x + x, origin.y + size.y), (idx % 4 == 0) ? majorCol : minorCol);
            idx = 0;
            for (f32 y = offY; y < size.y; y += step, ++idx)
                dl->AddLine(ImVec2(origin.x, origin.y + y), ImVec2(origin.x + size.x, origin.y + y), (idx % 4 == 0) ? majorCol : minorCol);
        }

        void drawBezierWire(ImDrawList* dl, ImVec2 p0, ImVec2 p1, ImU32 col, f32 thickness = 2.6f)
        {
            const f32 dx = (std::max)(48.0f, std::abs(p1.x - p0.x) * 0.52f);
            dl->AddBezierCubic(p0, ImVec2(p0.x + dx, p0.y), ImVec2(p1.x - dx, p1.y), p1, col, thickness);
        }

        ImU32 conduitPinColor(ConduitPinType t) noexcept
        {
            switch (t)
            {
                case ConduitPinType::Exec:   return IM_COL32(245, 248, 255, 255);
                case ConduitPinType::Float:  return IM_COL32( 58, 222, 134, 255);
                case ConduitPinType::Bool:   return IM_COL32(236,  72,  82, 255);
                case ConduitPinType::Vec3:   return IM_COL32(248, 184,  48, 255);
                case ConduitPinType::String: return IM_COL32(218,  92, 242, 255);
            }
            return IM_COL32(200, 200, 200, 255);
        }

        ImU32 conduitHeaderColor(ConduitNodeKind k) noexcept
        {
            if (k <= ConduitNodeKind::OnAvatarNear) return IM_COL32(158, 42, 52, 255);   // Events: Crimson
            if (k <= ConduitNodeKind::FlipFlop)     return IM_COL32( 46, 98, 168, 255);  // Flow: Sapphire
            if (k <= ConduitNodeKind::DistanceToAvatar) return IM_COL32( 36, 138, 92, 255); // Math/Query: Emerald
            return IM_COL32(188, 108, 28, 255);                                          // World Actions: Molten Amber
        }

        ImU32 prismPinColor(PrismPinType t) noexcept
        {
            switch (t)
            {
                case PrismPinType::Float: return IM_COL32( 66, 224, 140, 255);
                case PrismPinType::Vec2:  return IM_COL32( 64, 198, 248, 255);
                case PrismPinType::Vec3:  return IM_COL32(248, 178,  52, 255);
            }
            return IM_COL32(200, 200, 200, 255);
        }

        ImU32 prismHeaderColor(PrismNodeKind k) noexcept
        {
            if (k == PrismNodeKind::MasterSurface) return IM_COL32(196, 106, 24, 255);
            if (k <= PrismNodeKind::Fresnel)       return IM_COL32( 34, 128, 164, 255);
            if (k <= PrismNodeKind::PannerUV)      return IM_COL32(124,  62, 168, 255);
            return IM_COL32( 44, 132, 86, 255);
        }
    }

    // =========================================================================
    // 1. ACHERON CONDUIT — Interactive Visual Scripting Node Graph Editor
    // =========================================================================
    void EditorUI::drawConduitGraphTab(Engine& engine)
    {
        auto& reg = engine.scene().registry();
        ecs::EntityId target = engine.selectedEntity();
        if (!target.isValid() || !reg.isAlive(target) || !reg.has<ecs::ConduitComponent>(target))
        {
            // Auto-focus first entity with a Conduit Graph (e.g. Aether_Relic_Altar!)
            reg.each<ecs::ConduitComponent>([&](ecs::EntityId e, ecs::ConduitComponent&) {
                if (!target.isValid() || !reg.has<ecs::ConduitComponent>(target)) target = e;
            });
        }

        ImGui::Columns(2, "##ConduitSplit", true);
        ImGui::SetColumnWidth(0, 295.0f);

        // --- Left Sidebar: Graph Controls, Presets, Add Node & Selected Node Params ---
        ImGui::BeginChild("##ConduitSide", ImVec2(0, 0), false);
        ImGui::PushFont(m_fontBold);
        ImGui::TextColored(ImVec4(0.98f, 0.62f, 0.18f, 1.0f), "Acheron Conduit Visual Scripting");
        ImGui::PopFont();

        std::string ownerName = "<None>";
        if (target.isValid() && reg.isAlive(target))
        {
            if (const auto* t = reg.tryGet<ecs::TagComponent>(target)) ownerName = t->name;
        }
        ImGui::Text("Target: %s", ownerName.c_str());

        if (!target.isValid() || !reg.isAlive(target))
        {
            ImGui::TextWrapped("Select an entity in the Realm Outliner to attach a live Conduit visual script.");
            ImGui::EndChild();
            ImGui::Columns(1);
            return;
        }

        auto* cc = reg.tryGet<ecs::ConduitComponent>(target);
        if (!cc)
        {
            if (ImGui::Button("+ Attach Conduit Graph to Entity", ImVec2(-1, 28)))
            {
                ecs::ConduitComponent newCc;
                newCc.graph = ConduitGraph::createProximityAltarPreset();
                reg.emplace<ecs::ConduitComponent>(target, std::move(newCc));
            }
            ImGui::EndChild();
            ImGui::Columns(1);
            return;
        }

        auto& g = cc->graph;
        ImGui::Checkbox("Active in Play Mode", &g.enabled);
        ImGui::SameLine();
        if (ImGui::SmallButton("Reset View")) m_conduitPan = { 16.0f, 12.0f };

        if (ImGui::BeginCombo("Preset", g.name.c_str()))
        {
            if (ImGui::Selectable("ProximityAltarPulse"))    { g = ConduitGraph::createProximityAltarPreset(); m_conduitSelectedNode = 0; }
            if (ImGui::Selectable("FloatingStoneOscillator")){ g = ConduitGraph::createFloatingStonePreset();  m_conduitSelectedNode = 0; }
            if (ImGui::Selectable("InteractiveBeaconToggle")){ g = ConduitGraph::createInteractiveBeaconPreset(); m_conduitSelectedNode = 0; }
            ImGui::EndCombo();
        }

        if (ImGui::Button("+ Add Node...", ImVec2(-1, 24))) ImGui::OpenPopup("##ConduitAddNode");
        if (ImGui::BeginPopup("##ConduitAddNode"))
        {
            auto addOpt = [&](const char* lbl, ConduitNodeKind k) {
                if (ImGui::MenuItem(lbl))
                {
                    auto& nd = g.addNode(k, { 180.0f - m_conduitPan.x, 80.0f - m_conduitPan.y });
                    m_conduitSelectedNode = nd.id;
                }
            };
            addOpt("Event: On Begin Play", ConduitNodeKind::OnBeginPlay);
            addOpt("Event: On Tick", ConduitNodeKind::OnTick);
            addOpt("Event: Key Pressed (J)", ConduitNodeKind::OnKeyPressed);
            addOpt("Event: Avatar In Radius", ConduitNodeKind::OnAvatarNear);
            ImGui::Separator();
            addOpt("Flow: Branch (If)", ConduitNodeKind::Branch);
            addOpt("Flow: Sequence", ConduitNodeKind::Sequence);
            addOpt("Flow: Do Once", ConduitNodeKind::DoOnce);
            addOpt("Flow: FlipFlop", ConduitNodeKind::FlipFlop);
            ImGui::Separator();
            addOpt("Math: Sine Wave", ConduitNodeKind::SinWave);
            addOpt("Query: Dist To Avatar", ConduitNodeKind::DistanceToAvatar);
            ImGui::Separator();
            addOpt("Action: Rotate Entity", ConduitNodeKind::RotateEntity);
            addOpt("Action: Hover Offset Y", ConduitNodeKind::HoverEntity);
            addOpt("Action: Burst Ember Sparks", ConduitNodeKind::BurstParticles);
            addOpt("Action: Show Banner", ConduitNodeKind::PostBanner);
            addOpt("Action: Add Score", ConduitNodeKind::AddScore);
            ImGui::EndPopup();
        }

        if (auto* selN = g.findNode(m_conduitSelectedNode))
        {
            ImGui::Separator();
            ImGui::TextColored(ImVec4(0.24f, 0.88f, 0.98f, 1.0f), "%s", selN->title.c_str());
            if (selN->kind == ConduitNodeKind::OnAvatarNear || selN->kind == ConduitNodeKind::CompareLess)
                ImGui::DragFloat("Radius / Threshold", &selN->paramFloat, 0.1f, 0.5f, 30.0f, "%.1f m");
            else if (selN->kind == ConduitNodeKind::RotateEntity)
                ImGui::DragFloat3("Deg/Sec", &selN->paramVec3.x, 1.0f, -360.0f, 360.0f, "%.0f");
            else if (selN->kind == ConduitNodeKind::SinWave)
            {
                ImGui::DragFloat("Freq", &selN->paramFloat, 0.05f, 0.1f, 20.0f);
                ImGui::DragFloat("Amp",  &selN->paramFloatB, 0.02f, 0.0f, 5.0f);
            }
            else if (selN->kind == ConduitNodeKind::BurstParticles || selN->kind == ConduitNodeKind::AddScore)
                ImGui::DragInt("Amount", &selN->paramInt, 1, 1, 500);
            else if (selN->kind == ConduitNodeKind::PostBanner)
            {
                char msgBuf[128]{};
                std::snprintf(msgBuf, sizeof(msgBuf), "%s", selN->paramString.c_str());
                if (ImGui::InputText("Banner", msgBuf, sizeof(msgBuf))) selN->paramString = msgBuf;
            }
            if (ImGui::SmallButton("Delete Selected Node"))
            {
                g.removeNode(selN->id);
                m_conduitSelectedNode = 0;
            }
        }
        else
        {
            ImGui::TextWrapped("Drag nodes, click Output->Input pins to wire, RMB-drag canvas to pan.");
        }
        ImGui::EndChild();

        // --- Right Interactive Visual Node Graph Canvas ---
        ImGui::NextColumn();
        ImGui::BeginChild("##ConduitCanvas", ImVec2(0, 0), true, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoMove);
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        const ImVec2 size   = ImGui::GetContentRegionAvail();
        ImDrawList* dl      = ImGui::GetWindowDrawList();
        drawTechnicalGrid(dl, origin, size, m_conduitPan);

        // Pan canvas with Right or Middle Mouse Drag
        if (ImGui::IsWindowHovered() && (ImGui::IsMouseDragging(ImGuiMouseButton_Right) || ImGui::IsMouseDragging(ImGuiMouseButton_Middle)))
        {
            const ImVec2 d = ImGui::GetIO().MouseDelta;
            m_conduitPan.x += d.x;
            m_conduitPan.y += d.y;
        }

        // Precompute pin screen positions for wires
        std::unordered_map<u32, ImVec2> pinPos;
        std::unordered_map<u32, ConduitPinType> pinType;
        constexpr f32 kNodeW = 178.0f;
        constexpr f32 kHdrH  = 22.0f;
        constexpr f32 kRowH  = 19.0f;

        for (const auto& n : g.nodes)
        {
            const ImVec2 np(origin.x + m_conduitPan.x + n.pos.x, origin.y + m_conduitPan.y + n.pos.y);
            for (usize i = 0; i < n.inputs.size(); ++i)
            {
                pinPos[n.inputs[i].id]  = ImVec2(np.x, np.y + kHdrH + 12.0f + static_cast<f32>(i) * kRowH);
                pinType[n.inputs[i].id] = n.inputs[i].type;
            }
            for (usize i = 0; i < n.outputs.size(); ++i)
            {
                pinPos[n.outputs[i].id]  = ImVec2(np.x + kNodeW, np.y + kHdrH + 12.0f + static_cast<f32>(i) * kRowH);
                pinType[n.outputs[i].id] = n.outputs[i].type;
            }
        }

        // Draw Bezier Connections
        for (const auto& lk : g.links)
        {
            auto itA = pinPos.find(lk.fromPin);
            auto itB = pinPos.find(lk.toPin);
            if (itA != pinPos.end() && itB != pinPos.end())
            {
                const ImU32 col = conduitPinColor(pinType[lk.fromPin]);
                drawBezierWire(dl, itA->second, itB->second, col, 2.6f);
            }
        }

        // Draw Nodes
        const f32 nowSec = static_cast<f32>(engine.timer().elapsedSeconds());
        for (auto& n : g.nodes)
        {
            const usize rows = (std::max)(n.inputs.size(), n.outputs.size());
            const f32 nodeH  = kHdrH + 12.0f + static_cast<f32>((std::max)(rows, static_cast<usize>(1))) * kRowH;
            const ImVec2 np(origin.x + m_conduitPan.x + n.pos.x, origin.y + m_conduitPan.y + n.pos.y);
            const ImVec2 nMax(np.x + kNodeW, np.y + nodeH);

            const bool selected = (m_conduitSelectedNode == n.id);
            const bool activePulse = (engine.mode() == EngineMode::Play && (nowSec - n.lastFiredElapsed) < 0.35f);

            dl->AddRectFilled(ImVec2(np.x + 3, np.y + 3), ImVec2(nMax.x + 3, nMax.y + 3), IM_COL32(0, 0, 0, 120), 6.0f);
            dl->AddRectFilled(np, nMax, IM_COL32(22, 26, 36, 242), 6.0f);
            dl->AddRectFilled(np, ImVec2(nMax.x, np.y + kHdrH), conduitHeaderColor(n.kind), 6.0f, ImDrawFlags_RoundCornersTop);
            const ImU32 borderCol = activePulse ? IM_COL32(56, 245, 255, 255)
                                  : (selected ? IM_COL32(248, 162, 42, 255) : IM_COL32(62, 72, 92, 220));
            dl->AddRect(np, nMax, borderCol, 6.0f, 0, (selected || activePulse) ? 2.2f : 1.1f);
            dl->AddText(ImVec2(np.x + 8, np.y + 4), IM_COL32(245, 248, 255, 255), n.title.c_str());

            // Draggable Node Header
            ImGui::SetCursorScreenPos(np);
            ImGui::PushID(static_cast<int>(n.id));
            ImGui::InvisibleButton("##ndDrag", ImVec2(kNodeW, kHdrH));
            if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left))
            {
                n.pos.x += ImGui::GetIO().MouseDelta.x;
                n.pos.y += ImGui::GetIO().MouseDelta.y;
                m_conduitSelectedNode = n.id;
            }
            if (ImGui::IsItemClicked()) m_conduitSelectedNode = n.id;

            // Input Pins
            for (usize i = 0; i < n.inputs.size(); ++i)
            {
                const ImVec2 pp = pinPos[n.inputs[i].id];
                const ImU32 pc  = conduitPinColor(n.inputs[i].type);
                dl->AddCircleFilled(pp, 5.2f, pc);
                dl->AddText(ImVec2(pp.x + 10.0f, pp.y - 7.0f), IM_COL32(210, 218, 232, 235), n.inputs[i].name.c_str());

                ImGui::SetCursorScreenPos(ImVec2(pp.x - 8, pp.y - 8));
                ImGui::PushID(static_cast<int>(n.inputs[i].id));
                if (ImGui::InvisibleButton("##inP", ImVec2(16, 16)))
                {
                    if (m_conduitLinking)
                    {
                        g.addLink(m_conduitLinkFromNode, m_conduitLinkFromPinIdx, n.id, static_cast<u32>(i));
                        m_conduitLinking = false;
                    }
                }
                ImGui::PopID();
            }

            // Output Pins
            for (usize i = 0; i < n.outputs.size(); ++i)
            {
                const ImVec2 pp = pinPos[n.outputs[i].id];
                const ImU32 pc  = conduitPinColor(n.outputs[i].type);
                dl->AddCircleFilled(pp, 5.2f, pc);
                const f32 tw = ImGui::CalcTextSize(n.outputs[i].name.c_str()).x;
                dl->AddText(ImVec2(pp.x - tw - 10.0f, pp.y - 7.0f), IM_COL32(210, 218, 232, 235), n.outputs[i].name.c_str());

                ImGui::SetCursorScreenPos(ImVec2(pp.x - 8, pp.y - 8));
                ImGui::PushID(static_cast<int>(n.outputs[i].id));
                if (ImGui::InvisibleButton("##outP", ImVec2(16, 16)))
                {
                    m_conduitLinking        = true;
                    m_conduitLinkFromNode   = n.id;
                    m_conduitLinkFromPinIdx = static_cast<u32>(i);
                }
                ImGui::PopID();
            }
            ImGui::PopID();
        }

        if (m_conduitLinking)
        {
            if (const auto* fn = g.findNode(m_conduitLinkFromNode); fn && m_conduitLinkFromPinIdx < fn->outputs.size())
            {
                const ImVec2 p0 = pinPos[fn->outputs[m_conduitLinkFromPinIdx].id];
                drawBezierWire(dl, p0, ImGui::GetMousePos(), IM_COL32(255, 220, 80, 230), 2.5f);
            }
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Right)) m_conduitLinking = false;
        }

        ImGui::EndChild();
        ImGui::Columns(1);
    }

    // =========================================================================
    // 2. PRISM SHADER GRAPH — Interactive Node Material -> Live DXC HLSL 6.0 PSO!
    // =========================================================================
    void EditorUI::drawPrismGraphTab(Engine& engine)
    {
        auto& g = engine.prismGraph();

        ImGui::Columns(2, "##PrismSplit", true);
        ImGui::SetColumnWidth(0, 315.0f);

        ImGui::BeginChild("##PrismSide", ImVec2(0, 0), false);
        ImGui::PushFont(m_fontBold);
        ImGui::TextColored(ImVec4(0.18f, 0.88f, 0.98f, 1.0f), "Prism Node Shader Graph (DXC SM 6.0)");
        ImGui::PopFont();

        if (ImGui::BeginCombo("Shader Preset", g.name.c_str()))
        {
            if (ImGui::Selectable("Prism_HoloShield (Fresnel Voronoi)"))    { g = PrismGraph::createHoloShieldPreset();        m_prismSelectedNode = 0; }
            if (ImGui::Selectable("Prism_MoltenMagma (Pulsing Fissures)"))  { g = PrismGraph::createMoltenMagmaPreset();       m_prismSelectedNode = 0; }
            if (ImGui::Selectable("Prism_AetherCrystal (Prismatic Shift)")) { g = PrismGraph::createIridescentCrystalPreset(); m_prismSelectedNode = 0; }
            ImGui::EndCombo();
        }

        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.56f, 0.42f, 1.0f));
        if (ImGui::Button("Compile HLSL 6.0 -> Live DX12 PSO", ImVec2(-1, 26)))
        {
            (void)g.compileAndApply(engine.renderer(), engine.assets());
            engine.audio().playEffect(SoundEffect::UiClick, 0.5f);
        }
        ImGui::PopStyleColor();

        if (ImGui::Button("Apply Shader to Selected Entity", ImVec2(-1, 23)))
        {
            if (!engine.renderer().hasCustomMaterialShader(g.name))
                (void)g.compileAndApply(engine.renderer(), engine.assets());
            if (engine.selectedEntity().isValid())
            {
                if (auto* mr = engine.scene().registry().tryGet<ecs::MeshRendererComponent>(engine.selectedEntity()))
                {
                    mr->material = engine.assets().findMaterial(g.targetMaterialName);
                    mr->materialName = g.targetMaterialName;
                    mr->useMeshSubmeshMaterials = false;
                }
            }
        }

        if (ImGui::SmallButton("+ Add Node")) ImGui::OpenPopup("##PrismAddNode");
        ImGui::SameLine();
        ImGui::Checkbox("View HLSL", &m_showGeneratedHlsl);
        ImGui::SameLine();
        if (ImGui::SmallButton("Reset View")) m_prismPan = { 16.0f, 12.0f };

        if (ImGui::BeginPopup("##PrismAddNode"))
        {
            auto addN = [&](const char* lbl, PrismNodeKind k) {
                if (ImGui::MenuItem(lbl))
                {
                    auto& nd = g.addNode(k, { 220.0f - m_prismPan.x, 70.0f - m_prismPan.y });
                    m_prismSelectedNode = nd.id;
                }
            };
            addN("Input: UV Coords", PrismNodeKind::UVCoords);
            addN("Input: Elapsed Time", PrismNodeKind::Time);
            addN("Input: Fresnel Rim", PrismNodeKind::Fresnel);
            ImGui::Separator();
            addN("Gen: Color Constant", PrismNodeKind::ConstColor);
            addN("Gen: Scalar Constant", PrismNodeKind::ConstFloat);
            addN("Gen: Voronoi Energy Cells", PrismNodeKind::VoronoiCells);
            addN("Gen: Procedural FBM Noise", PrismNodeKind::SimplexNoise);
            addN("Gen: Sine Wave Pulse", PrismNodeKind::WavePulse);
            addN("Gen: UV Panner", PrismNodeKind::PannerUV);
            ImGui::Separator();
            addN("Math: Add", PrismNodeKind::Add);
            addN("Math: Multiply", PrismNodeKind::Multiply);
            addN("Math: Blend (Lerp)", PrismNodeKind::Lerp);
            addN("Math: Power", PrismNodeKind::Pow);
            ImGui::EndPopup();
        }

        ImGui::PushStyleColor(ImGuiCol_Text, g.lastCompileOk ? ImVec4(0.32f, 0.94f, 0.56f, 1.0f) : ImVec4(0.96f, 0.65f, 0.24f, 1.0f));
        ImGui::TextWrapped("%s", g.lastCompileStatus.c_str());
        ImGui::PopStyleColor();

        if (auto* selN = g.findNode(m_prismSelectedNode))
        {
            ImGui::Separator();
            ImGui::TextColored(ImVec4(0.98f, 0.68f, 0.22f, 1.0f), "%s", selN->title.c_str());
            if (selN->kind == PrismNodeKind::ConstColor)
                ImGui::ColorEdit3("HDR Color", &selN->paramColor.x, ImGuiColorEditFlags_HDR | ImGuiColorEditFlags_Float);
            else if (selN->kind == PrismNodeKind::PannerUV)
                ImGui::DragFloat2("Scroll UV/s", &selN->paramVec2.x, 0.02f, -4.0f, 4.0f);
            else if (selN->kind != PrismNodeKind::MasterSurface && selN->kind != PrismNodeKind::UVCoords)
                ImGui::DragFloat("Param", &selN->paramFloat, 0.05f, 0.01f, 32.0f, "%.2f");
            if (selN->kind != PrismNodeKind::MasterSurface && ImGui::SmallButton("Delete Node"))
            {
                g.removeNode(selN->id);
                m_prismSelectedNode = 0;
            }
        }
        ImGui::EndChild();

        // --- Right Side: Interactive Shader Node Canvas OR Live Generated HLSL 6.0 Source ---
        ImGui::NextColumn();
        if (m_showGeneratedHlsl)
        {
            if (g.lastGeneratedHlsl.empty()) g.lastGeneratedHlsl = g.generateHlsl();
            ImGui::BeginChild("##HlslPreview", ImVec2(0, 0), true, ImGuiWindowFlags_HorizontalScrollbar);
            ImGui::PushFont(m_fontMono);
            ImGui::TextUnformatted(g.lastGeneratedHlsl.c_str());
            ImGui::PopFont();
            ImGui::EndChild();
        }
        else
        {
            ImGui::BeginChild("##PrismCanvas", ImVec2(0, 0), true, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoMove);
            const ImVec2 origin = ImGui::GetCursorScreenPos();
            const ImVec2 size   = ImGui::GetContentRegionAvail();
            ImDrawList* dl      = ImGui::GetWindowDrawList();
            drawTechnicalGrid(dl, origin, size, m_prismPan);

            if (ImGui::IsWindowHovered() && (ImGui::IsMouseDragging(ImGuiMouseButton_Right) || ImGui::IsMouseDragging(ImGuiMouseButton_Middle)))
            {
                const ImVec2 d = ImGui::GetIO().MouseDelta;
                m_prismPan.x += d.x; m_prismPan.y += d.y;
            }

            std::unordered_map<u32, ImVec2> pinPos;
            std::unordered_map<u32, PrismPinType> pinType;
            constexpr f32 kNodeW = 166.0f;
            constexpr f32 kHdrH  = 22.0f;
            constexpr f32 kRowH  = 18.0f;

            for (const auto& n : g.nodes)
            {
                const ImVec2 np(origin.x + m_prismPan.x + n.pos.x, origin.y + m_prismPan.y + n.pos.y);
                for (usize i = 0; i < n.inputs.size(); ++i)
                {
                    pinPos[n.inputs[i].id]  = ImVec2(np.x, np.y + kHdrH + 11.0f + static_cast<f32>(i) * kRowH);
                    pinType[n.inputs[i].id] = n.inputs[i].type;
                }
                for (usize i = 0; i < n.outputs.size(); ++i)
                {
                    pinPos[n.outputs[i].id]  = ImVec2(np.x + kNodeW, np.y + kHdrH + 11.0f + static_cast<f32>(i) * kRowH);
                    pinType[n.outputs[i].id] = n.outputs[i].type;
                }
            }

            for (const auto& lk : g.links)
            {
                auto itA = pinPos.find(lk.fromPin);
                auto itB = pinPos.find(lk.toPin);
                if (itA != pinPos.end() && itB != pinPos.end())
                    drawBezierWire(dl, itA->second, itB->second, prismPinColor(pinType[lk.fromPin]), 2.6f);
            }

            for (auto& n : g.nodes)
            {
                const usize rows = (std::max)(n.inputs.size(), n.outputs.size());
                const f32 nodeH  = kHdrH + 10.0f + static_cast<f32>((std::max)(rows, static_cast<usize>(1))) * kRowH;
                const ImVec2 np(origin.x + m_prismPan.x + n.pos.x, origin.y + m_prismPan.y + n.pos.y);
                const ImVec2 nMax(np.x + kNodeW, np.y + nodeH);
                const bool sel = (m_prismSelectedNode == n.id);

                dl->AddRectFilled(ImVec2(np.x + 3, np.y + 3), ImVec2(nMax.x + 3, nMax.y + 3), IM_COL32(0, 0, 0, 120), 6.0f);
                dl->AddRectFilled(np, nMax, IM_COL32(22, 26, 36, 242), 6.0f);
                dl->AddRectFilled(np, ImVec2(nMax.x, np.y + kHdrH), prismHeaderColor(n.kind), 6.0f, ImDrawFlags_RoundCornersTop);
                dl->AddRect(np, nMax, sel ? IM_COL32(48, 224, 248, 255) : IM_COL32(62, 72, 92, 220), 6.0f, 0, sel ? 2.2f : 1.1f);
                dl->AddText(ImVec2(np.x + 8, np.y + 4), IM_COL32(245, 248, 255, 255), n.title.c_str());

                ImGui::SetCursorScreenPos(np);
                ImGui::PushID(static_cast<int>(n.id + 10000));
                ImGui::InvisibleButton("##pDrag", ImVec2(kNodeW, kHdrH));
                if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left))
                {
                    n.pos.x += ImGui::GetIO().MouseDelta.x;
                    n.pos.y += ImGui::GetIO().MouseDelta.y;
                    m_prismSelectedNode = n.id;
                }
                if (ImGui::IsItemClicked()) m_prismSelectedNode = n.id;

                for (usize i = 0; i < n.inputs.size(); ++i)
                {
                    const ImVec2 pp = pinPos[n.inputs[i].id];
                    dl->AddCircleFilled(pp, 5.0f, prismPinColor(n.inputs[i].type));
                    dl->AddText(ImVec2(pp.x + 9, pp.y - 7), IM_COL32(210, 218, 232, 235), n.inputs[i].name.c_str());
                    ImGui::SetCursorScreenPos(ImVec2(pp.x - 8, pp.y - 8));
                    ImGui::PushID(static_cast<int>(n.inputs[i].id));
                    if (ImGui::InvisibleButton("##pinIn", ImVec2(16, 16)) && m_prismLinking)
                    {
                        g.addLink(m_prismLinkFromNode, m_prismLinkFromPinIdx, n.id, static_cast<u32>(i));
                        m_prismLinking = false;
                    }
                    ImGui::PopID();
                }

                for (usize i = 0; i < n.outputs.size(); ++i)
                {
                    const ImVec2 pp = pinPos[n.outputs[i].id];
                    dl->AddCircleFilled(pp, 5.0f, prismPinColor(n.outputs[i].type));
                    const f32 tw = ImGui::CalcTextSize(n.outputs[i].name.c_str()).x;
                    dl->AddText(ImVec2(pp.x - tw - 9, pp.y - 7), IM_COL32(210, 218, 232, 235), n.outputs[i].name.c_str());
                    ImGui::SetCursorScreenPos(ImVec2(pp.x - 8, pp.y - 8));
                    ImGui::PushID(static_cast<int>(n.outputs[i].id));
                    if (ImGui::InvisibleButton("##pinOut", ImVec2(16, 16)))
                    {
                        m_prismLinking        = true;
                        m_prismLinkFromNode   = n.id;
                        m_prismLinkFromPinIdx = static_cast<u32>(i);
                    }
                    ImGui::PopID();
                }
                ImGui::PopID();
            }

            if (m_prismLinking)
            {
                if (const auto* fn = g.findNode(m_prismLinkFromNode); fn && m_prismLinkFromPinIdx < fn->outputs.size())
                    drawBezierWire(dl, pinPos[fn->outputs[m_prismLinkFromPinIdx].id], ImGui::GetMousePos(), IM_COL32(48, 224, 248, 230), 2.5f);
                if (ImGui::IsMouseClicked(ImGuiMouseButton_Right)) m_prismLinking = false;
            }
            ImGui::EndChild();
        }
        ImGui::Columns(1);
    }

    // =========================================================================
    // 3. LANDSCAPE SCULPTOR, FOLIAGE SCATTER BRUSH & AI NAVMESH PANEL
    // =========================================================================
    void EditorUI::drawLandscapeFoliageTab(Engine& engine)
    {
        ImGui::Columns(3, "##WorldToolsCols", true);

        // Col 1: Real-Time Landscape Sculptor & Layer Painter
        ImGui::PushFont(m_fontBold);
        ImGui::TextColored(ImVec4(0.98f, 0.62f, 0.18f, 1.0f), "Landscape Sculpt & Splat Painter");
        ImGui::PopFont();

        const bool sculptOn = (engine.toolMode() == EditorToolMode::LandscapeSculpt);
        if (sculptOn) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.88f, 0.48f, 0.14f, 1.0f));
        if (ImGui::Button(sculptOn ? "Active: Sculpting Viewport (LMB Drag)" : "Enable Landscape Sculpt Brush", ImVec2(-1, 26)))
            engine.setToolMode(sculptOn ? EditorToolMode::Select : EditorToolMode::LandscapeSculpt);
        if (sculptOn) ImGui::PopStyleColor();

        auto& lb = engine.landscapeBrush();
        const char* modes[] = { "Raise Hills", "Lower Valley", "Smooth Terrain", "Flatten Plateau", "Noise Erode",
                                "Paint Meadow Grass", "Paint Stone Path", "Paint Cliff Rock", "Paint Alpine Snow" };
        int mIdx = static_cast<int>(lb.mode);
        if (ImGui::Combo("Brush", &mIdx, modes, 9))
        {
            lb.mode = static_cast<LandscapeBrushMode>(mIdx);
            engine.setToolMode(EditorToolMode::LandscapeSculpt);
        }
        ImGui::SliderFloat("Brush Radius", &lb.radius, 1.5f, 22.0f, "%.1f m");
        ImGui::SliderFloat("Strength", &lb.strength, 0.5f, 18.0f, "%.1f");

        if (ImGui::SmallButton("Valley"))
        {
            engine.scene().landscape().generateCitadelValley(1337);
            engine.rebuildLandscapeGpuMesh();
            engine.scene().navGrid().bake(engine.scene());
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Alpine Peaks"))
        {
            engine.scene().landscape().generateAlpinePeaks(2026);
            engine.rebuildLandscapeGpuMesh();
            engine.scene().navGrid().bake(engine.scene());
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Flat Meadow"))
        {
            engine.scene().landscape().generateFlatMeadow();
            engine.rebuildLandscapeGpuMesh();
            engine.scene().navGrid().bake(engine.scene());
        }

        // Col 2: Foliage & World Prop Scatter Brush
        ImGui::NextColumn();
        ImGui::PushFont(m_fontBold);
        ImGui::TextColored(ImVec4(0.28f, 0.90f, 0.52f, 1.0f), "Foliage & Prop Scatter Brush");
        ImGui::PopFont();

        const bool folOn = (engine.toolMode() == EditorToolMode::FoliagePaint);
        if (folOn) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.14f, 0.60f, 0.36f, 1.0f));
        if (ImGui::Button(folOn ? "Active: Painting Foliage (LMB Drag)" : "Enable Foliage Scatter Brush", ImVec2(-1, 26)))
            engine.setToolMode(folOn ? EditorToolMode::Select : EditorToolMode::FoliagePaint);
        if (folOn) ImGui::PopStyleColor();

        auto& fb = engine.foliageBrush();
        const char* folAssets[] = { "OakTree", "PineTree", "GrassTuft", "SculptedBoulder", "AetherCrystalCluster", "AncientColumn", "RunicObelisk" };
        if (ImGui::BeginCombo("Scatter Asset", fb.meshName.c_str()))
        {
            for (const char* a : folAssets)
                if (ImGui::Selectable(a, fb.meshName == a)) { fb.meshName = a; engine.setToolMode(EditorToolMode::FoliagePaint); }
            ImGui::EndCombo();
        }
        ImGui::SliderFloat("Spacing", &fb.densitySpacing, 0.8f, 10.0f, "%.1f m");
        ImGui::SliderFloat("Min Scale", &fb.minScale, 0.4f, 2.0f, "%.2f");
        ImGui::SliderFloat("Max Scale", &fb.maxScale, 0.5f, 3.0f, "%.2f");

        // Col 3: A* AI Navigation Mesh (NavGrid)
        ImGui::NextColumn();
        ImGui::PushFont(m_fontBold);
        ImGui::TextColored(ImVec4(0.18f, 0.86f, 0.96f, 1.0f), "AI Navigation Grid (A* Pathfinding)");
        ImGui::PopFont();

        auto& nav = engine.scene().navGrid();
        if (ImGui::Button("Re-Bake NavGrid Over Landscape", ImVec2(-1, 26)))
        {
            nav.bake(engine.scene());
            engine.audio().playEffect(SoundEffect::UiClick, 0.45f);
        }
        ImGui::Checkbox("Show NavMesh & AI Path Overlay", &nav.showDebugOverlay);
        ImGui::SliderFloat("Max Walk Slope", &nav.maxWalkableSlopeDeg, 15.0f, 65.0f, "%.0f deg");

        u32 walkCount = 0;
        for (u8 w : nav.walkable) if (w) ++walkCount;
        ImGui::TextDisabled("Grid: %ux%u cells | Walkable: %u / %zu", nav.cellsX, nav.cellsZ, walkCount, nav.walkable.size());
        ImGui::TextDisabled("Press Play Realm to watch Guardian Golem patrol via A*!");
        ImGui::Columns(1);
    }
}
