#include <Acheron/Editor/EditorUI.h>
#include <Acheron/Application/Engine.h>
#include <Acheron/Core/Logger.h>
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace acheron
{
    namespace
    {
        ui::Color conduitPinColor(ConduitPinType t) noexcept
        {
            switch (t)
            {
                case ConduitPinType::Exec:   return ui::Color::hex(0xF8FAFC);
                case ConduitPinType::Float:  return ui::Color::hex(0x22D3EE);
                case ConduitPinType::Bool:   return ui::Color::hex(0xEF4444);
                case ConduitPinType::Vec3:   return ui::Color::hex(0xF59E0B);
                case ConduitPinType::String: return ui::Color::hex(0xC084FC);
            }
            return ui::Theme::textPrimary;
        }

        ui::Color conduitHeaderColor(ConduitNodeKind k) noexcept
        {
            const int v = static_cast<int>(k);
            if (v <= static_cast<int>(ConduitNodeKind::OnTimerInterval)) return ui::Color::hex(0xB91C1C); // Events = Crimson
            if (v <= static_cast<int>(ConduitNodeKind::CooldownGate))    return ui::Color::hex(0x1D4ED8); // Flow = Cobalt
            if (v <= static_cast<int>(ConduitNodeKind::SetVariable))     return ui::Color::hex(0x047857); // Math/Vars = Emerald
            return ui::Color::hex(0xB45309); // Actions = Amber
        }

        ui::Color prismPinColor(PrismPinType t) noexcept
        {
            switch (t)
            {
                case PrismPinType::Float: return ui::Color::hex(0x38BDF8);
                case PrismPinType::Vec2:  return ui::Color::hex(0x34D399);
                case PrismPinType::Vec3:  return ui::Color::hex(0xF472B6);
            }
            return ui::Theme::textPrimary;
        }

        ui::Color prismHeaderColor(PrismNodeKind k) noexcept
        {
            if (k == PrismNodeKind::MasterSurface) return ui::Color::hex(0xBE185D);
            if (k == PrismNodeKind::SampleTexture || k == PrismNodeKind::SimplexNoise ||
                k == PrismNodeKind::VoronoiCells  || k == PrismNodeKind::CheckerPattern)
                return ui::Color::hex(0x0F766E);
            if (k <= PrismNodeKind::ConstColor) return ui::Color::hex(0x1D4ED8);
            return ui::Color::hex(0x7E22CE);
        }

        void drawDotGrid(ui::AcheronUI& ui, ui::Rect canvas, Vec2 pan, f32 zoom)
        {
            using namespace ui;
            ui.drawRect(canvas, Color::hex(0x090C12), 5.0f, Theme::borderSubtle, 1.0f);
            const f32 step = (std::max)(14.0f, 26.0f * zoom);
            const f32 ox = std::fmod(pan.x, step);
            const f32 oy = std::fmod(pan.y, step);
            const f32 startX = canvas.x + ((ox < 0.0f) ? (ox + step) : ox);
            const f32 startY = canvas.y + ((oy < 0.0f) ? (oy + step) : oy);
            const Color dotCol = Color::hex(0x283248);

            for (f32 y = startY; y < canvas.bottom(); y += step)
            {
                for (f32 x = startX; x < canvas.right(); x += step)
                {
                    ui.drawRect({ x - 1.0f, y - 1.0f, 2.0f, 2.0f }, dotCol);
                }
            }
        }
    }

    // =========================================================================
    // Tab 2: Native DirectX 12 GPU SDF Conduit Visual Scripting Graph
    // =========================================================================
    void EditorUI::drawConduitGraphTab(Engine& engine, ui::Rect r)
    {
        using namespace ui;
        auto& ui  = *m_ui;
        auto& reg = engine.scene().registry();

        ecs::EntityId e = engine.selectedEntity();
        if (!e.isValid() || !reg.isAlive(e) || !reg.has<ecs::ConduitComponent>(e))
        {
            // Auto-select first entity with ConduitComponent if user opens tab directly
            reg.each<ecs::ConduitComponent>([&](ecs::EntityId cid, const ecs::ConduitComponent&) {
                if (!e.isValid() || !reg.has<ecs::ConduitComponent>(e)) e = cid;
            });
        }

        if (!e.isValid() || !reg.isAlive(e) || !reg.has<ecs::ConduitComponent>(e))
        {
            const Rect btnR{ r.center().x - 135.0f, r.center().y - 16.0f, 270.0f, 32.0f };
            if (ui.button("cn_attach_new", btnR, "+ Attach Conduit Graph to Selected", ButtonStyle::accent(Theme::accentAmberDk)))
            {
                if (engine.selectedEntity().isValid())
                {
                    auto& cc = reg.emplace<ecs::ConduitComponent>(engine.selectedEntity());
                    cc.graph = ConduitGraph::createProximityAltarPreset();
                }
            }
            return;
        }

        auto& g = reg.get<ecs::ConduitComponent>(e).graph;
        const auto* tag = reg.tryGet<ecs::TagComponent>(e);

        // Top Toolbar
        f32 tx = r.x + 8.0f;
        const f32 ty = r.y + 6.0f;
        ui.drawTextClipped({ tx, ty, 204.0f, 22.0f }, std::string("CONDUIT: ") + (tag ? tag->name : "Entity"), FontId::Bold, Theme::accentAmber, 0.0f);
        tx += 212.0f;

        const u64 addPopId = ui.makeId("conduit_add_node_pop");
        if (ui.button("cn_addbtn", { tx, ty, 94.0f, 22.0f }, "+ Add Node", ButtonStyle::accent(Theme::accentAmberDk)))
        {
            m_conduitAddPos = { (-m_conduitPan.x + 220.0f) / m_conduitZoom, (-m_conduitPan.y + 60.0f) / m_conduitZoom };
            ui.openPopup(addPopId, { tx, ty + 24.0f });
        }
        tx += 100.0f;

        if (ui.button("cn_p1", { tx, ty, 88.0f, 22.0f }, "Altar Preset")) { g = ConduitGraph::createProximityAltarPreset(); m_conduitSelectedNode = 0; } tx += 94.0f;
        if (ui.button("cn_p2", { tx, ty, 88.0f, 22.0f }, "Float Preset")) { g = ConduitGraph::createFloatingStonePreset();  m_conduitSelectedNode = 0; } tx += 94.0f;
        if (ui.button("cn_p3", { tx, ty, 100.0f, 22.0f }, "Beacon Preset")){ g = ConduitGraph::createInteractiveBeaconPreset(); m_conduitSelectedNode = 0; } tx += 106.0f;

        if (ui.button("cn_save", { tx, ty, 124.0f, 22.0f }, "Save .achconduit", ButtonStyle::accent(Theme::accentCyanDk)))
        {
            const auto outP = engine.projectManager().info().conduitsDir / (g.name + ".achconduit");
            auto res = g.saveToFile(outP.string());
            m_conduitStatus = res ? ("Saved " + outP.filename().string()) : res.error();
        }
        tx += 130.0f;
        if (ui.button("cn_rstv", { tx, ty, 84.0f, 22.0f }, "Reset View")) { m_conduitPan = { 20.0f, 18.0f }; m_conduitZoom = 1.0f; }
        tx += 90.0f;
        if (!m_conduitStatus.empty())
            ui.drawTextClipped({ tx, ty, (std::max)(40.0f, r.right() - tx - 8.0f), 22.0f }, m_conduitStatus, FontId::Small, Theme::accentEmerald, 0.0f);

        // Main Split: Interactive GPU SDF Canvas + Right Node Inspector
        const f32 inspW = 248.0f;
        const Rect canvas{ r.x + 8.0f, ty + 28.0f, (std::max)(260.0f, r.w - inspW - 24.0f), (std::max)(80.0f, r.h - 40.0f) };
        const Rect inspR{ canvas.right() + 8.0f, canvas.y, inspW, canvas.h };

        ui.pushClipRect(canvas);
        drawDotGrid(ui, canvas, m_conduitPan, m_conduitZoom);

        const bool canvasHov = ui.isHovered(canvas);
        // Zoom with Mouse Wheel + Pan with MMB or RMB Drag
        if (canvasHov && std::abs(ui.wheelDelta()) > 0.01f)
        {
            m_conduitZoom = std::clamp(m_conduitZoom + ui.wheelDelta() * 0.08f, 0.55f, 1.50f);
        }
        if (canvasHov && (ui.mouseDown(2) || (ui.mouseDown(1) && ui.mouseDelta().lengthSq() > 0.25f)))
        {
            m_conduitPan += ui.mouseDelta();
        }
        if (canvasHov && ui.mousePressed(1))
        {
            m_conduitAddPos = (ui.mousePos() - canvas.pos() - m_conduitPan) * (1.0f / m_conduitZoom);
            ui.openPopup(addPopId, ui.mousePos());
        }

        const f32 z = m_conduitZoom;
        const f32 nodeW = 192.0f * z;
        const f32 hdrH  = 24.0f * z;
        const f32 rowH  = 21.0f * z;

        auto toScreen = [&](Vec2 gp) -> Vec2 { return canvas.pos() + m_conduitPan + gp * z; };
        auto pinPos = [&](const ConduitNode& nd, usize pinIdx, bool isOut) -> Vec2 {
            const Vec2 sp = toScreen(nd.pos);
            return { isOut ? (sp.x + nodeW) : sp.x, sp.y + hdrH + (static_cast<f32>(pinIdx) + 0.5f) * rowH + 4.0f * z };
        };

        // 1. Draw Smooth Glowing Cubic Bezier Links
        u32 linkToDelete = 0;
        for (const auto& lk : g.links)
        {
            const auto* fn = g.findNode(lk.fromNode);
            const auto* tn = g.findNode(lk.toNode);
            if (!fn || !tn) continue;
            usize fIdx = 0, tIdx = 0;
            ConduitPinType pt = ConduitPinType::Exec;
            for (usize i = 0; i < fn->outputs.size(); ++i) if (fn->outputs[i].id == lk.fromPin) { fIdx = i; pt = fn->outputs[i].type; break; }
            for (usize i = 0; i < tn->inputs.size();  ++i) if (tn->inputs[i].id  == lk.toPin)   { tIdx = i; break; }

            const Vec2 p0 = pinPos(*fn, fIdx, true);
            const Vec2 p3 = pinPos(*tn, tIdx, false);
            const f32 tangent = (std::max)(44.0f * z, std::abs(p3.x - p0.x) * 0.45f);
            const bool pulsing = (ui.elapsedTime() - lk.lastFiredElapsed) < 0.45f;
            const Color wCol = pulsing ? Theme::accentAmber : conduitPinColor(pt);
            ui.drawBezierWire(p0, { p0.x + tangent, p0.y }, { p3.x - tangent, p3.y }, p3,
                (pulsing ? 3.2f : 2.2f) * z, wCol, pulsing);

            // Click wire midpoint with Alt+LMB to disconnect
            const Vec2 mid = (p0 + p3) * 0.5f;
            if (ui.altDown() && (ui.mousePos() - mid).lengthSq() < 100.0f && ui.mousePressed(0))
                linkToDelete = lk.id;
        }
        if (linkToDelete != 0) g.removeLink(linkToDelete);

        // Live pending Bezier wire while dragging from an output pin
        if (m_conduitLinking)
        {
            if (const auto* fn = g.findNode(m_conduitLinkFromNode))
            {
                const Vec2 p0 = pinPos(*fn, m_conduitLinkFromPinIdx, true);
                const Vec2 p3 = ui.mousePos();
                const f32 tangent = (std::max)(40.0f, std::abs(p3.x - p0.x) * 0.45f);
                ui.drawBezierWire(p0, { p0.x + tangent, p0.y }, { p3.x - tangent, p3.y }, p3, 2.5f, Theme::accentCyan, true);
            }
        }

        // 2. Draw SDF Rounded Nodes & Pins
        bool hitAnyPin = false;
        for (auto& nd : g.nodes)
        {
            const Vec2 sp = toScreen(nd.pos);
            const usize maxRows = (std::max<usize>)(1, (std::max)(nd.inputs.size(), nd.outputs.size()));
            const f32 nodeH = hdrH + static_cast<f32>(maxRows) * rowH + 10.0f * z;
            const Rect nr{ sp.x, sp.y, nodeW, nodeH };
            const bool selected = (m_conduitSelectedNode == nd.id);
            const bool fired    = (ui.elapsedTime() - nd.lastFiredElapsed) < 0.40f;

            const Color bCol = fired ? Theme::accentAmber : (selected ? Theme::accentCyan : Theme::borderStrong);
            ui.drawRect(nr, Color::hex(0x141925).withAlpha(0.95f), 7.0f * z, bCol, (selected || fired) ? 2.0f : 1.0f, fired ? 12.0f : 8.0f);

            const Color hc = conduitHeaderColor(nd.kind);
            ui.drawRectGrad({ nr.x + 1.0f, nr.y + 1.0f, nr.w - 2.0f, hdrH }, hc, hc.brighten(0.72f), 6.0f * z);
            ui.drawTextClipped({ nr.x + 8.0f * z, nr.y + 2.0f * z, nr.w - 14.0f * z, hdrH }, nd.title, FontId::Small, Color::hex(0xFFFFFF), 0.0f);

            // Input Pins
            for (usize pi = 0; pi < nd.inputs.size(); ++pi)
            {
                const Vec2 pp = pinPos(nd, pi, false);
                const Color pc = conduitPinColor(nd.inputs[pi].type);
                const bool pHov = (ui.mousePos() - pp).lengthSq() <= (9.0f * z) * (9.0f * z);
                ui.drawCircle(pp, (pHov ? 6.5f : 5.0f) * z, pc, Color::hex(0x0B0D12), 1.5f, pHov ? 3.0f : 0.0f);
                ui.drawText({ pp.x + 9.0f * z, pp.y - 7.0f * z }, nd.inputs[pi].name, FontId::Small, Theme::textSecondary);
                if (m_conduitLinking && pHov && ui.mouseReleased(0))
                {
                    g.addLink(m_conduitLinkFromNode, m_conduitLinkFromPinIdx, nd.id, static_cast<u32>(pi));
                    m_conduitLinking = false;
                    hitAnyPin = true;
                }
            }

            // Output Pins
            for (usize pi = 0; pi < nd.outputs.size(); ++pi)
            {
                const Vec2 pp = pinPos(nd, pi, true);
                const Color pc = conduitPinColor(nd.outputs[pi].type);
                const bool pHov = (ui.mousePos() - pp).lengthSq() <= (9.0f * z) * (9.0f * z);
                ui.drawCircle(pp, (pHov ? 6.5f : 5.0f) * z, pc, Color::hex(0x0B0D12), 1.5f, pHov ? 3.0f : 0.0f);
                const f32 tw = ui.fonts().measureText(FontId::Small, nd.outputs[pi].name).x;
                ui.drawText({ pp.x - tw - 9.0f * z, pp.y - 7.0f * z }, nd.outputs[pi].name, FontId::Small, Theme::textSecondary);
                if (pHov && ui.mousePressed(0))
                {
                    m_conduitLinking = true;
                    m_conduitLinkFromNode = nd.id;
                    m_conduitLinkFromPinIdx = static_cast<u32>(pi);
                    hitAnyPin = true;
                }
            }

            // Node Header Drag & Select
            if (!hitAnyPin && canvasHov && ui.isHovered(nr) && ui.mousePressed(0))
            {
                m_conduitSelectedNode = nd.id;
                m_conduitDraggingNode = nd.id;
                m_conduitDragOffset   = (ui.mousePos() - sp) * (1.0f / z);
            }
        }

        if (m_conduitDraggingNode != 0)
        {
            if (ui.mouseDown(0))
            {
                if (auto* nd = g.findNode(m_conduitDraggingNode))
                    nd->pos = (ui.mousePos() - canvas.pos() - m_conduitPan) * (1.0f / z) - m_conduitDragOffset;
            }
            else m_conduitDraggingNode = 0;
        }
        if (m_conduitLinking && ui.mouseReleased(0)) m_conduitLinking = false;

        ui.drawText({ canvas.x + 10.0f, canvas.bottom() - 18.0f },
            "RMB: +Add Node | Drag Pin->Pin: Connect | Alt+Click Wire: Cut | Wheel: Zoom | MMB Drag: Pan",
            FontId::Small, Theme::textMuted);
        ui.popClipRect();

        // Right-side Selected Conduit Node Inspector
        ui.drawRect(inspR, Theme::bgPanelDeep, 5.0f, Theme::borderSubtle, 1.0f);
        if (auto* sel = g.findNode(m_conduitSelectedNode))
        {
            f32 px = inspR.x + 10.0f, py = inspR.y + 8.0f, pw = inspR.w - 20.0f;
            ui.drawText({ px, py }, sel->title, FontId::Bold, Theme::accentAmber); py += 24.0f;
            ui.dragFloat("cn_pf",  { px, py, pw, 20.0f }, "Param A", sel->paramFloat,  0.05f, -500.0f, 500.0f); py += 24.0f;
            ui.dragFloat("cn_pfb", { px, py, pw, 20.0f }, "Param B", sel->paramFloatB, 0.05f, -500.0f, 500.0f); py += 24.0f;
            if (sel->kind == ConduitNodeKind::SetLightColor || sel->kind == ConduitNodeKind::SetColorTint)
                ui.colorSwatch3("cn_pc", { px, py, pw, 22.0f }, "Color", sel->paramVec3);
            else
                ui.vec3Control("cn_pv", { px, py, pw, 22.0f }, "Vec3", sel->paramVec3, 0.25f);
            py += 26.0f;
            ui.textInput("cn_ps", { px, py, pw, 22.0f }, sel->paramString, "Text / Var Name"); py += 26.0f;
            f32 pIntF = static_cast<f32>(sel->paramInt);
            if (ui.dragFloat("cn_pi", { px, py, pw, 20.0f }, "Int/Key", pIntF, 0.5f, 0.0f, 10000.0f, "%.0f"))
                sel->paramInt = static_cast<i32>(pIntF);
            py += 28.0f;
            if (ui.button("cn_delnd", { px, py, pw, 24.0f }, "Delete Selected Node", ButtonStyle::accent(Theme::accentCrimson)))
            {
                g.removeNode(sel->id);
                m_conduitSelectedNode = 0;
            }
        }
        else
        {
            ui.drawTextAligned(inspR, "Click any Conduit node\nto edit its parameters.", FontId::Small, Theme::textMuted, TextAlign::Center, 0.0f);
        }

        // Categorized "+ Add Conduit Node" Shadowed Popup
        if (ui.isPopupOpen(addPopId))
        {
            const Vec2 anchor = ui.popupAnchor();
            ui.deferPopupDraw([this, &g, addPopId, anchor]() {
                auto& u = *m_ui;
                struct AddOpt { const char* name; ConduitNodeKind kind; Color col; };
                static const AddOpt opts[] = {
                    { "Event: On Begin Play",     ConduitNodeKind::OnBeginPlay,       Color::hex(0xEF4444) },
                    { "Event: On Tick",           ConduitNodeKind::OnTick,            Color::hex(0xEF4444) },
                    { "Event: Timer Interval",    ConduitNodeKind::OnTimerInterval,   Color::hex(0xEF4444) },
                    { "Event: Avatar In Radius",  ConduitNodeKind::OnAvatarNear,      Color::hex(0xEF4444) },
                    { "Event: Key Pressed",       ConduitNodeKind::OnKeyPressed,      Color::hex(0xEF4444) },
                    { "Flow: Branch (If)",        ConduitNodeKind::Branch,            Color::hex(0x3B82F6) },
                    { "Flow: Sequence",           ConduitNodeKind::Sequence,          Color::hex(0x3B82F6) },
                    { "Flow: Do Once",            ConduitNodeKind::DoOnce,            Color::hex(0x3B82F6) },
                    { "Flow: FlipFlop",           ConduitNodeKind::FlipFlop,          Color::hex(0x3B82F6) },
                    { "Flow: Cooldown Gate",      ConduitNodeKind::CooldownGate,      Color::hex(0x3B82F6) },
                    { "Math: Sine Wave",          ConduitNodeKind::SinWave,           Color::hex(0x10B981) },
                    { "Math: Add / Multiply",     ConduitNodeKind::MathAdd,           Color::hex(0x10B981) },
                    { "Math: Random Range",       ConduitNodeKind::RandomRange,       Color::hex(0x10B981) },
                    { "Logic: Compare A < B",     ConduitNodeKind::CompareLess,       Color::hex(0x10B981) },
                    { "Var: Get Float Variable",  ConduitNodeKind::GetVariable,       Color::hex(0x10B981) },
                    { "Var: Set Float Variable",  ConduitNodeKind::SetVariable,       Color::hex(0x10B981) },
                    { "Action: Rotate Entity",    ConduitNodeKind::RotateEntity,      Color::hex(0xF59E0B) },
                    { "Action: Move Velocity",    ConduitNodeKind::MoveEntity,        Color::hex(0xF59E0B) },
                    { "Action: Hover Offset Y",   ConduitNodeKind::HoverEntity,       Color::hex(0xF59E0B) },
                    { "Light: Set Intensity",     ConduitNodeKind::SetLightIntensity, Color::hex(0xF59E0B) },
                    { "Light: Set Color",         ConduitNodeKind::SetLightColor,     Color::hex(0xF59E0B) },
                    { "Material: Set Color Tint", ConduitNodeKind::SetColorTint,      Color::hex(0xF59E0B) },
                    { "Physics: Apply Impulse",   ConduitNodeKind::ApplyImpulse,      Color::hex(0xF59E0B) },
                    { "Action: Launch Orb",       ConduitNodeKind::SpawnOrb,          Color::hex(0xF59E0B) },
                    { "VFX: Burst Particles",     ConduitNodeKind::BurstParticles,    Color::hex(0xF59E0B) },
                    { "HUD: Show Banner",         ConduitNodeKind::PostBanner,        Color::hex(0xF59E0B) }
                };
                const f32 pw = 232.0f, ph = 310.0f;
                const Rect popR{ std::clamp(anchor.x, 6.0f, u.screenWidth() - pw - 6.0f),
                                 std::clamp(anchor.y, 6.0f, u.screenHeight() - ph - 6.0f), pw, ph };
                u.registerPanelRect(popR);
                u.drawRect(popR, Theme::bgElevated, 6.0f, Theme::borderStrong, 1.0f, 12.0f);

                const Rect listR = popR.inset(4.0f);
                const f32 scY = u.beginScrollArea("cn_add_sc", listR, static_cast<f32>(_countof(opts)) * 22.0f + 8.0f);
                f32 py = listR.y + 2.0f - scY;
                for (const auto& o : opts)
                {
                    const Rect rr{ listR.x + 2.0f, py, listR.w - 12.0f, 20.0f };
                    const bool h = rr.contains(u.mousePos()) && listR.contains(u.mousePos());
                    if (h) u.drawRect(rr, o.col.withAlpha(0.28f), 4.0f);
                    u.drawCircle({ rr.x + 8.0f, rr.center().y }, 3.0f, o.col);
                    u.drawTextAligned({ rr.x + 16.0f, rr.y, rr.w - 18.0f, rr.h }, o.name, FontId::Small,
                        h ? Color::hex(0xFFFFFF) : Theme::textPrimary, TextAlign::Left, 0.0f);
                    if (h && u.mousePressed(0))
                    {
                        m_conduitSelectedNode = g.addNode(o.kind, m_conduitAddPos).id;
                        u.closePopup(addPopId);
                    }
                    py += 22.0f;
                }
                u.endScrollArea();
                if (u.mousePressed(0) && !popR.contains(u.mousePos())) u.closePopup(addPopId);
            });
        }
    }

    // =========================================================================
    // Tab 3: Native DirectX 12 GPU SDF Prism Node Shader Graph (Live HLSL SM 6.0)
    // =========================================================================
    void EditorUI::drawPrismGraphTab(Engine& engine, ui::Rect r)
    {
        using namespace ui;
        auto& ui = *m_ui;
        auto& g  = engine.prismGraph();

        f32 tx = r.x + 8.0f;
        const f32 ty = r.y + 6.0f;
        ui.drawText({ tx, ty + 3.0f }, "PRISM SHADER:", FontId::Bold, Color::hex(0xF472B6));
        tx += 120.0f;

        if (ui.button("pr_comp", { tx, ty, 148.0f, 22.0f }, "Compile & Apply", ButtonStyle::accent(Theme::accentEmeraldDk)))
        {
            auto res = g.compileAndApply(engine.renderer(), engine.assets());
            if (res && engine.selectedEntity().isValid())
            {
                if (auto* mr = engine.scene().registry().tryGet<ecs::MeshRendererComponent>(engine.selectedEntity()))
                {
                    mr->materialName = g.targetMaterialName;
                    mr->material     = engine.assets().findMaterial(g.targetMaterialName);
                }
            }
        }
        tx += 154.0f;

        const u64 addPopId = ui.makeId("prism_add_node_pop");
        if (ui.button("pr_add", { tx, ty, 92.0f, 22.0f }, "+ Add Node", ButtonStyle::accent(Theme::accentViolet)))
        {
            m_prismAddPos = { (-m_prismPan.x + 220.0f) / m_prismZoom, (-m_prismPan.y + 60.0f) / m_prismZoom };
            ui.openPopup(addPopId, { tx, ty + 24.0f });
        }
        tx += 98.0f;

        if (ui.button("pr_holo", { tx, ty, 84.0f, 22.0f }, "HoloShield")) { g = PrismGraph::createHoloShieldPreset(); (void)g.compileAndApply(engine.renderer(), engine.assets()); } tx += 90.0f;
        if (ui.button("pr_mag",  { tx, ty, 88.0f, 22.0f }, "MoltenLava")) { g = PrismGraph::createMoltenMagmaPreset(); (void)g.compileAndApply(engine.renderer(), engine.assets()); } tx += 94.0f;
        if (ui.button("pr_crys", { tx, ty, 90.0f, 22.0f }, "AetherGem"))  { g = PrismGraph::createIridescentCrystalPreset(); (void)g.compileAndApply(engine.renderer(), engine.assets()); } tx += 96.0f;

        if (ui.button("pr_save", { tx, ty, 108.0f, 22.0f }, "Save .achprism", ButtonStyle::accent(Theme::accentCyanDk)))
        {
            const auto outP = engine.projectManager().info().shadersDir / (g.name + ".achprism");
            auto res = g.saveToFile(outP.string());
            m_prismStatus = res ? ("Saved " + outP.filename().string()) : res.error();
        }
        tx += 114.0f;
        if (ui.toggleButton("pr_hlsl", { tx, ty, 84.0f, 22.0f }, "View HLSL", m_showGeneratedHlsl, Theme::accentCyan))
            m_showGeneratedHlsl = !m_showGeneratedHlsl;
        tx += 90.0f;
        ui.drawTextClipped({ tx, ty + 2.0f, (std::max)(40.0f, r.right() - tx - 8.0f), 18.0f },
            m_prismStatus.empty() ? g.lastCompileStatus : m_prismStatus, FontId::Small,
            g.lastCompileOk ? Theme::accentEmerald : Theme::accentAmber, 0.0f);

        const f32 inspW = 248.0f;
        const Rect canvas{ r.x + 8.0f, ty + 28.0f, (std::max)(260.0f, r.w - inspW - 24.0f), (std::max)(80.0f, r.h - 40.0f) };
        const Rect inspR{ canvas.right() + 8.0f, canvas.y, inspW, canvas.h };

        if (m_showGeneratedHlsl)
        {
            std::string hlslPreview = g.generateHlsl(&engine.assets());
            ui.codeEditor("prism_hlsl_view", canvas, hlslPreview, true, nullptr);
        }
        else
        {
            ui.pushClipRect(canvas);
            drawDotGrid(ui, canvas, m_prismPan, m_prismZoom);

            const bool canvasHov = ui.isHovered(canvas);
            if (canvasHov && std::abs(ui.wheelDelta()) > 0.01f)
                m_prismZoom = std::clamp(m_prismZoom + ui.wheelDelta() * 0.08f, 0.55f, 1.50f);
            if (canvasHov && (ui.mouseDown(2) || (ui.mouseDown(1) && ui.mouseDelta().lengthSq() > 0.25f)))
                m_prismPan += ui.mouseDelta();
            if (canvasHov && ui.mousePressed(1))
            {
                m_prismAddPos = (ui.mousePos() - canvas.pos() - m_prismPan) * (1.0f / m_prismZoom);
                ui.openPopup(addPopId, ui.mousePos());
            }

            const f32 z = m_prismZoom;
            const f32 nodeW = 186.0f * z;
            const f32 hdrH  = 24.0f * z;
            const f32 rowH  = 20.0f * z;
            auto toScreen = [&](Vec2 gp) -> Vec2 { return canvas.pos() + m_prismPan + gp * z; };
            auto pinPos = [&](const PrismNode& nd, usize pinIdx, bool isOut) -> Vec2 {
                const Vec2 sp = toScreen(nd.pos);
                return { isOut ? (sp.x + nodeW) : sp.x, sp.y + hdrH + (static_cast<f32>(pinIdx) + 0.5f) * rowH + 4.0f * z };
            };

            u32 delLink = 0;
            for (const auto& lk : g.links)
            {
                const auto* fn = g.findNode(lk.fromNode);
                const auto* tn = g.findNode(lk.toNode);
                if (!fn || !tn) continue;
                usize fIdx = 0, tIdx = 0;
                PrismPinType pt = PrismPinType::Float;
                for (usize i = 0; i < fn->outputs.size(); ++i) if (fn->outputs[i].id == lk.fromPin) { fIdx = i; pt = fn->outputs[i].type; break; }
                for (usize i = 0; i < tn->inputs.size();  ++i) if (tn->inputs[i].id  == lk.toPin)   { tIdx = i; break; }
                const Vec2 p0 = pinPos(*fn, fIdx, true);
                const Vec2 p3 = pinPos(*tn, tIdx, false);
                const f32 tang = (std::max)(42.0f * z, std::abs(p3.x - p0.x) * 0.45f);
                ui.drawBezierWire(p0, { p0.x + tang, p0.y }, { p3.x - tang, p3.y }, p3, 2.4f * z, prismPinColor(pt), true);
                if (ui.altDown() && (ui.mousePos() - (p0 + p3) * 0.5f).lengthSq() < 100.0f && ui.mousePressed(0))
                    delLink = lk.id;
            }
            if (delLink != 0) g.removeLink(delLink);

            if (m_prismLinking)
            {
                if (const auto* fn = g.findNode(m_prismLinkFromNode))
                {
                    const Vec2 p0 = pinPos(*fn, m_prismLinkFromPinIdx, true);
                    const Vec2 p3 = ui.mousePos();
                    const f32 tang = (std::max)(40.0f, std::abs(p3.x - p0.x) * 0.45f);
                    ui.drawBezierWire(p0, { p0.x + tang, p0.y }, { p3.x - tang, p3.y }, p3, 2.5f, Color::hex(0xF472B6), true);
                }
            }

            bool hitPin = false;
            for (auto& nd : g.nodes)
            {
                const Vec2 sp = toScreen(nd.pos);
                const usize rows = (std::max<usize>)(1, (std::max)(nd.inputs.size(), nd.outputs.size()));
                const f32 nodeH = hdrH + static_cast<f32>(rows) * rowH + 10.0f * z;
                const Rect nr{ sp.x, sp.y, nodeW, nodeH };
                const bool sel = (m_prismSelectedNode == nd.id);

                ui.drawRect(nr, Color::hex(0x141824).withAlpha(0.95f), 7.0f * z,
                    sel ? Color::hex(0xF472B6) : Theme::borderStrong, sel ? 2.0f : 1.0f, 8.0f);
                const Color hc = prismHeaderColor(nd.kind);
                ui.drawRectGrad({ nr.x + 1.0f, nr.y + 1.0f, nr.w - 2.0f, hdrH }, hc, hc.brighten(0.72f), 6.0f * z);
                ui.drawTextClipped({ nr.x + 8.0f * z, nr.y + 2.0f * z, nr.w - 14.0f * z, hdrH }, nd.title, FontId::Small, Color::hex(0xFFFFFF), 0.0f);

                for (usize pi = 0; pi < nd.inputs.size(); ++pi)
                {
                    const Vec2 pp = pinPos(nd, pi, false);
                    const bool ph = (ui.mousePos() - pp).lengthSq() <= (9.0f * z) * (9.0f * z);
                    ui.drawCircle(pp, (ph ? 6.5f : 5.0f) * z, prismPinColor(nd.inputs[pi].type), Color::hex(0x0B0D12), 1.5f);
                    ui.drawText({ pp.x + 9.0f * z, pp.y - 7.0f * z }, nd.inputs[pi].name, FontId::Small, Theme::textSecondary);
                    if (m_prismLinking && ph && ui.mouseReleased(0))
                    {
                        g.addLink(m_prismLinkFromNode, m_prismLinkFromPinIdx, nd.id, static_cast<u32>(pi));
                        m_prismLinking = false;
                        hitPin = true;
                    }
                }
                for (usize pi = 0; pi < nd.outputs.size(); ++pi)
                {
                    const Vec2 pp = pinPos(nd, pi, true);
                    const bool ph = (ui.mousePos() - pp).lengthSq() <= (9.0f * z) * (9.0f * z);
                    ui.drawCircle(pp, (ph ? 6.5f : 5.0f) * z, prismPinColor(nd.outputs[pi].type), Color::hex(0x0B0D12), 1.5f);
                    const f32 tw = ui.fonts().measureText(FontId::Small, nd.outputs[pi].name).x;
                    ui.drawText({ pp.x - tw - 9.0f * z, pp.y - 7.0f * z }, nd.outputs[pi].name, FontId::Small, Theme::textSecondary);
                    if (ph && ui.mousePressed(0))
                    {
                        m_prismLinking = true;
                        m_prismLinkFromNode = nd.id;
                        m_prismLinkFromPinIdx = static_cast<u32>(pi);
                        hitPin = true;
                    }
                }
                if (!hitPin && canvasHov && ui.isHovered(nr) && ui.mousePressed(0))
                {
                    m_prismSelectedNode = nd.id;
                    m_prismDraggingNode = nd.id;
                    m_prismDragOffset   = (ui.mousePos() - sp) * (1.0f / z);
                }
            }

            if (m_prismDraggingNode != 0)
            {
                if (ui.mouseDown(0))
                {
                    if (auto* nd = g.findNode(m_prismDraggingNode))
                        nd->pos = (ui.mousePos() - canvas.pos() - m_prismPan) * (1.0f / z) - m_prismDragOffset;
                }
                else m_prismDraggingNode = 0;
            }
            if (m_prismLinking && ui.mouseReleased(0)) m_prismLinking = false;
            ui.popClipRect();
        }

        // Right Prism Node Property Inspector
        ui.drawRect(inspR, Theme::bgPanelDeep, 5.0f, Theme::borderSubtle, 1.0f);
        if (auto* sel = g.findNode(m_prismSelectedNode))
        {
            f32 px = inspR.x + 10.0f, py = inspR.y + 8.0f, pw = inspR.w - 20.0f;
            ui.drawText({ px, py }, sel->title, FontId::Bold, Color::hex(0xF472B6)); py += 24.0f;

            if (sel->kind == PrismNodeKind::ConstColor)
            {
                ui.colorSwatch3("pr_col", { px, py, pw, 22.0f }, "Color", sel->paramColor); py += 26.0f;
            }
            else if (sel->kind == PrismNodeKind::SampleTexture)
            {
                const auto texs = engine.assets().listTextureNames();
                i32 ti = 0;
                for (usize i = 0; i < texs.size(); ++i) if (texs[i] == sel->paramString) ti = static_cast<i32>(i);
                if (!texs.empty() && ui.comboBox("pr_tex", { px, py, pw, 22.0f }, "Texture", texs, ti))
                    sel->paramString = texs[static_cast<usize>(ti)];
                py += 26.0f;
                ui.dragFloat("pr_tux", { px, py, pw * 0.48f, 20.0f }, "Tile X", sel->paramVec2.x, 0.05f, 0.1f, 32.0f);
                ui.dragFloat("pr_tuy", { px + pw * 0.52f, py, pw * 0.48f, 20.0f }, "Tile Y", sel->paramVec2.y, 0.05f, 0.1f, 32.0f);
                py += 26.0f;
            }
            else if (sel->kind == PrismNodeKind::PannerUV)
            {
                ui.dragFloat("pr_px", { px, py, pw, 20.0f }, "Speed U", sel->paramVec2.x, 0.02f, -5.0f, 5.0f); py += 24.0f;
                ui.dragFloat("pr_py", { px, py, pw, 20.0f }, "Speed V", sel->paramVec2.y, 0.02f, -5.0f, 5.0f); py += 24.0f;
            }
            else
            {
                ui.dragFloat("pr_fa", { px, py, pw, 20.0f }, "Param A", sel->paramFloat,  0.05f, -50.0f, 50.0f); py += 24.0f;
                ui.dragFloat("pr_fb", { px, py, pw, 20.0f }, "Param B", sel->paramFloatB, 0.05f, -50.0f, 50.0f); py += 24.0f;
            }

            if (sel->kind != PrismNodeKind::MasterSurface)
            {
                py += 8.0f;
                if (ui.button("pr_delnd", { px, py, pw, 24.0f }, "Delete Selected Node", ButtonStyle::accent(Theme::accentCrimson)))
                {
                    g.removeNode(sel->id);
                    m_prismSelectedNode = 0;
                }
            }
        }
        else
        {
            ui.drawTextAligned(inspR, "Click any Prism shader node\nto inspect its parameters.", FontId::Small, Theme::textMuted, TextAlign::Center, 0.0f);
        }

        // "+ Add Prism Node" Popup
        if (ui.isPopupOpen(addPopId))
        {
            const Vec2 anchor = ui.popupAnchor();
            ui.deferPopupDraw([this, &g, addPopId, anchor]() {
                auto& u = *m_ui;
                struct AddOpt { const char* name; PrismNodeKind kind; Color col; };
                static const AddOpt opts[] = {
                    { "Input: UV Coords",         PrismNodeKind::UVCoords,       Color::hex(0x3B82F6) },
                    { "Input: Elapsed Time",      PrismNodeKind::Time,           Color::hex(0x3B82F6) },
                    { "Input: World Position",    PrismNodeKind::WorldPos,       Color::hex(0x3B82F6) },
                    { "Input: World Normal",      PrismNodeKind::WorldNormal,    Color::hex(0x3B82F6) },
                    { "Input: Fresnel Rim",       PrismNodeKind::Fresnel,        Color::hex(0x3B82F6) },
                    { "Const: Scalar Float",      PrismNodeKind::ConstFloat,     Color::hex(0x38BDF8) },
                    { "Const: RGB Color",         PrismNodeKind::ConstColor,     Color::hex(0xF472B6) },
                    { "Texture: Sample 2D Map",   PrismNodeKind::SampleTexture,  Color::hex(0x14B8A6) },
                    { "Pattern: FBM Noise",       PrismNodeKind::SimplexNoise,   Color::hex(0x14B8A6) },
                    { "Pattern: Voronoi Cells",   PrismNodeKind::VoronoiCells,   Color::hex(0x14B8A6) },
                    { "Pattern: Checkerboard",    PrismNodeKind::CheckerPattern, Color::hex(0x14B8A6) },
                    { "Pattern: Sine Wave Pulse", PrismNodeKind::WavePulse,      Color::hex(0x14B8A6) },
                    { "UV: Panner Scroll",        PrismNodeKind::PannerUV,       Color::hex(0x34D399) },
                    { "Math: Add",                PrismNodeKind::Add,            Color::hex(0xA855F7) },
                    { "Math: Subtract",           PrismNodeKind::Subtract,       Color::hex(0xA855F7) },
                    { "Math: Multiply",           PrismNodeKind::Multiply,       Color::hex(0xA855F7) },
                    { "Math: Lerp (Blend)",       PrismNodeKind::Lerp,           Color::hex(0xA855F7) },
                    { "Math: Smoothstep",         PrismNodeKind::Smoothstep,     Color::hex(0xA855F7) },
                    { "Math: Clamp",              PrismNodeKind::Clamp,          Color::hex(0xA855F7) },
                    { "Math: Power",              PrismNodeKind::Pow,            Color::hex(0xA855F7) }
                };
                const f32 pw = 224.0f, ph = 290.0f;
                const Rect popR{ std::clamp(anchor.x, 6.0f, u.screenWidth() - pw - 6.0f),
                                 std::clamp(anchor.y, 6.0f, u.screenHeight() - ph - 6.0f), pw, ph };
                u.registerPanelRect(popR);
                u.drawRect(popR, Theme::bgElevated, 6.0f, Theme::borderStrong, 1.0f, 12.0f);

                const Rect listR = popR.inset(4.0f);
                const f32 scY = u.beginScrollArea("pr_add_sc", listR, static_cast<f32>(_countof(opts)) * 22.0f + 8.0f);
                f32 py = listR.y + 2.0f - scY;
                for (const auto& o : opts)
                {
                    const Rect rr{ listR.x + 2.0f, py, listR.w - 12.0f, 20.0f };
                    const bool h = rr.contains(u.mousePos()) && listR.contains(u.mousePos());
                    if (h) u.drawRect(rr, o.col.withAlpha(0.28f), 4.0f);
                    u.drawCircle({ rr.x + 8.0f, rr.center().y }, 3.0f, o.col);
                    u.drawTextAligned({ rr.x + 16.0f, rr.y, rr.w - 18.0f, rr.h }, o.name, FontId::Small,
                        h ? Color::hex(0xFFFFFF) : Theme::textPrimary, TextAlign::Left, 0.0f);
                    if (h && u.mousePressed(0))
                    {
                        m_prismSelectedNode = g.addNode(o.kind, m_prismAddPos).id;
                        u.closePopup(addPopId);
                    }
                    py += 22.0f;
                }
                u.endScrollArea();
                if (u.mousePressed(0) && !popR.contains(u.mousePos())) u.closePopup(addPopId);
            });
        }
    }
}
