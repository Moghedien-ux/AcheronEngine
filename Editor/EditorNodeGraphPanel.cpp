// Acheron Studio — visual node-based Material Graph Editor panel built with AcheronUI.
// Supports pan/zoom canvas, draggable nodes, cubic Bezier links, typed pins, inline node
// properties, live HLSL preview, and one-click compilation into MaterialBinning PSOs.
#include "EditorApp.h"
#include <Acheron/Content/MaterialGraph.h>
#include <Acheron/Core/Logger.h>
#include <algorithm>
#include <unordered_map>
#include <cmath>
#include <format>

namespace acheron::editor
{
    using namespace content;
    using namespace world;
    using ui::Rect;
    using ui::rgba;

    namespace
    {
        u32 pinColor(MatPinType t)
        {
            if (t == MatPinType::Float) return rgba(100, 215, 245);
            if (t == MatPinType::Vec2)  return rgba(120, 225, 130);
            return rgba(245, 195, 75);
        }

        void drawBezier(ui::DrawList& dl, Vec2 p0, Vec2 p3, u32 col, f32 thickness)
        {
            const f32 dx = (std::max)(45.0f, std::abs(p3.x - p0.x) * 0.5f);
            const Vec2 p1{ p0.x + dx, p0.y };
            const Vec2 p2{ p3.x - dx, p3.y };
            constexpr int kSteps = 20;
            Vec2 prev = p0;
            for (int i = 1; i <= kSteps; ++i)
            {
                const f32 t = static_cast<f32>(i) / kSteps;
                const f32 u = 1.0f - t;
                const Vec2 pt = p0 * (u * u * u) + p1 * (3.0f * u * u * t) + p2 * (3.0f * u * t * t) + p3 * (t * t * t);
                dl.line(prev, pt, col, thickness);
                prev = pt;
            }
        }
    }

    void EditorApp::drawMaterialGraphPanel(const Rect& r)
    {
        const ui::Style& st = m_ui.style();
        const auto& graphs = m_assets->materialGraphs();
        if (m_activeMatGraph == 0 && !graphs.empty()) m_activeMatGraph = graphs.front();

        MaterialGraphAsset* graph = m_assets->materialGraph(m_activeMatGraph);

        // ---- Top toolbar inside Material Graph tab ------------------------------------
        const f32 barH = m_ui.frameHeight() + 6.0f * st.scale;
        const Rect bar{ r.x + st.padding, r.y + m_ui.frameHeight() + st.padding + 2.0f, r.w - st.padding * 2, barH };
        m_ui.allocate(bar.w, bar.h);

        // Graph combo
        std::vector<std::string> names;
        i32 curIdx = 0;
        for (usize i = 0; i < graphs.size(); ++i)
        {
            names.push_back(m_assets->nameOf(graphs[i]));
            if (graphs[i] == m_activeMatGraph) curIdx = static_cast<i32>(i);
        }

        const f32 comboW = 148.0f * st.scale;
        m_ui.beginPanel("##mgBar", { bar.x - st.padding, bar.y - st.padding, bar.w + st.padding * 2, bar.h + st.padding * 2 }, false, 0);
        if (!names.empty())
        {
            const Rect cr = m_ui.allocate(comboW, m_ui.frameHeight());
            m_ui.beginPanel("##mgCombo", { cr.x - st.padding, cr.y - st.padding, cr.w + st.padding * 2, cr.h + st.padding * 2 }, false, 0);
            if (m_ui.combo("##mgSel", curIdx, names))
            {
                m_activeMatGraph = graphs[curIdx];
                m_selectedGraphNode = 0;
                graph = m_assets->materialGraph(m_activeMatGraph);
            }
            m_ui.endPanel();
            m_ui.sameLine(4);
        }
        if (m_ui.button("+ New", { 56 * st.scale, 0 }))
        {
            beginEdit("New Material Graph");
            m_activeMatGraph = m_assets->createMaterialGraph("Custom Graph");
            graph = m_assets->materialGraph(m_activeMatGraph);
            if (graph) ensureValidMaterialGraph(*graph);
            m_selectedGraphNode = 0;
        }
        m_ui.sameLine(3);
        if (m_ui.button("+ Node", { 60 * st.scale, 0 }) && graph) m_ui.openPopup("##mgAddNode");
        m_ui.sameLine(3);
        if (m_ui.button("Del", { 38 * st.scale, 0 }) && graph && m_selectedGraphNode != 0)
        {
            auto it = std::find_if(graph->nodes.begin(), graph->nodes.end(),
                [&](const MatGraphNode& n) { return n.id == m_selectedGraphNode && n.kind != MatNodeKind::PbrOutput; });
            if (it != graph->nodes.end())
            {
                beginEdit("Delete Graph Node");
                const u32 delId = it->id;
                graph->nodes.erase(it);
                std::erase_if(graph->links, [&](const MatGraphLink& l) { return l.fromNode == delId || l.toNode == delId; });
                m_selectedGraphNode = 0;
                graph->dirty = true;
                ++graph->revision;
            }
        }
        m_ui.sameLine(3);
        if (m_ui.button("Compile", { 66 * st.scale, 0 }) && graph)
        {
            graph->dirty = true;
            ++graph->revision;
            std::string hlsl, err;
            if (generateMaterialGraphHlsl(*graph, *m_assets, hlsl, err)) notify(std::format("Compiled material graph '{}'", graph->name));
            else notify(std::format("Graph error: {}", err));
        }
        m_ui.sameLine(3);
        if (m_ui.button("Apply", { 54 * st.scale, 0 }) && graph && m_scene.isValid(m_selected))
        {
            if (auto* mr = m_scene.registry().tryGet<MeshRendererComponent>(m_selected))
            {
                beginEdit("Assign Material Graph");
                // Find or create a MaterialAsset bound to this graph
                u64 matId = 0;
                for (u64 mid : m_assets->materials())
                {
                    if (const MaterialAsset* m = m_assets->material(mid); m && m->materialGraph.id == graph->id) { matId = mid; break; }
                }
                if (matId == 0)
                {
                    MaterialAsset ma{};
                    ma.name = std::format("Graph: {}", graph->name);
                    ma.materialGraph.id = graph->id;
                    matId = m_assets->addMaterial(std::format("project://materials/graph_{:X}", graph->id), std::move(ma));
                }
                mr->material.id = matId;
                notify(std::format("Assigned '{}' to '{}'", graph->name, m_scene.name(m_selected)));
            }
        }
        m_ui.sameLine(4);
        if (m_ui.button(m_showGraphHlsl ? "Hide HLSL" : "HLSL", { 68 * st.scale, 0 })) m_showGraphHlsl = !m_showGraphHlsl;
        if (graph)
        {
            m_ui.sameLine(10);
            const bool ok = graph->compileError.empty();
            m_ui.text(ok ? "Status: OK" : graph->compileError, ok ? rgba(110, 235, 140) : rgba(255, 110, 100));
        }

        if (m_ui.beginPopup("##mgAddNode") && graph)
        {
            for (u8 k = 1; k < static_cast<u8>(MatNodeKind::Count); ++k)
            {
                const auto kind = static_cast<MatNodeKind>(k);
                if (m_ui.menuItem(nodeKindName(kind)))
                {
                    beginEdit("Add Graph Node");
                    MatGraphNode n{};
                    n.id     = graph->nextId++;
                    n.kind   = kind;
                    n.title  = nodeKindName(kind);
                    n.pos    = { 160.0f - m_graphPan.x + static_cast<f32>((graph->nodes.size() % 5) * 28),
                                 60.0f - m_graphPan.y + static_cast<f32>((graph->nodes.size() % 4) * 24) };
                    n.scalar = (kind == MatNodeKind::Fresnel) ? 2.5f : (kind == MatNodeKind::Checker ? 8.0f : 1.0f);
                    n.vec3   = { 0.85f, 0.55f, 0.25f };
                    graph->nodes.push_back(n);
                    m_selectedGraphNode = n.id;
                    graph->dirty = true;
                    ++graph->revision;
                }
            }
            m_ui.endPopup();
        }
        m_ui.endPanel();

        if (!graph)
        {
            m_ui.textDim("Click '+ New Graph' to create a node-based PBR shader.");
            return;
        }
        ensureValidMaterialGraph(*graph);

        // ---- Split: Canvas (left) + Node Inspector / HLSL drawer (right) --------------
        const Rect body = m_ui.contentRegion();
        const f32 sideW = (m_selectedGraphNode != 0 || m_showGraphHlsl) ? (std::min)(250.0f * st.scale, body.w * 0.35f) : 0.0f;
        const Rect canvas{ body.x, body.y, (std::max)(80.0f, body.w - sideW - (sideW > 0 ? 6.0f : 0.0f)), (std::max)(60.0f, body.h) };
        const Rect side{ canvas.right() + 6.0f, body.y, sideW, canvas.h };

        const platform::InputState& in = m_window->input();
        const bool canvasHovered = m_ui.isHovering(canvas) && !m_ui.anyItemActive();
        if (canvasHovered)
        {
            if (in.wheel != 0) m_graphZoom = std::clamp(m_graphZoom * (in.wheel > 0 ? 1.1f : 1.0f / 1.1f), 0.45f, 1.8f);
            if (in.mouseDown[2] || (in.alt && in.mouseDown[0]))
            {
                m_graphPan.x += in.rawDeltaX / m_graphZoom;
                m_graphPan.y += in.rawDeltaY / m_graphZoom;
            }
        }

        // ---- Canvas rendering ---------------------------------------------------------
        ui::DrawList& dl = m_ui.draw();
        dl.pushClip(canvas);
        dl.rectFilled(canvas, rgba(20, 21, 25));

        const f32 z = m_graphZoom * st.scale;
        const f32 gridStep = 28.0f * z;
        const f32 ox = std::fmod(m_graphPan.x * z, gridStep);
        const f32 oy = std::fmod(m_graphPan.y * z, gridStep);
        for (f32 x = canvas.x + ox; x < canvas.right(); x += gridStep) dl.line({ x, canvas.y }, { x, canvas.bottom() }, rgba(34, 36, 42));
        for (f32 y = canvas.y + oy; y < canvas.bottom(); y += gridStep) dl.line({ canvas.x, y }, { canvas.right(), y }, rgba(34, 36, 42));

        auto toScreen = [&](Vec2 gp) -> Vec2 { return { canvas.x + (gp.x + m_graphPan.x) * z, canvas.y + (gp.y + m_graphPan.y) * z }; };

        struct PinPos { u32 nodeId; u32 slot; bool isOutput; MatPinType type; Vec2 pos; };
        std::vector<PinPos> allPins;

        // Labels are drawn at the UI font size (they don't scale with zoom), so rows are never
        // shorter than a text line and each node is wide enough for its widest input label plus
        // its widest output label; otherwise the two columns overlap on the same row.
        const f32 lineH = m_font.lineHeight();
        const f32 headH = (std::max)(22.0f * z, lineH + 6.0f);
        const f32 rowH  = (std::max)(18.0f * z, lineH + 2.0f);
        const f32 pinR  = 5.0f * z;
        const f32 labelPad = 9.0f * z;
        std::unordered_map<u32, f32> nodeWidths;
        nodeWidths.reserve(graph->nodes.size());
        for (const MatGraphNode& n : graph->nodes)
        {
            f32 maxIn = 0.0f, maxOut = 0.0f;
            for (const auto& p : nodeInputSpecs(n.kind)) maxIn = (std::max)(maxIn, m_ui.textWidth(p.name));
            for (const auto& p : nodeOutputSpecs(n.kind)) maxOut = (std::max)(maxOut, m_ui.textWidth(p.name));
            const f32 title = m_ui.textWidth(n.title.empty() ? nodeKindName(n.kind) : n.title.c_str()) + 12.0f * z;
            const f32 columns = maxIn + maxOut + 2.0f * labelPad + (maxIn > 0.0f && maxOut > 0.0f ? 14.0f : 0.0f);
            nodeWidths[n.id] = (std::max)({ 148.0f * z, title, columns });
        }
        auto nodeWidth = [&](const MatGraphNode& n) { return nodeWidths[n.id]; };

        auto nodeHeight = [&](const MatGraphNode& n) -> f32 {
            const usize rows = (std::max<usize>)((std::max)(nodeInputSpecs(n.kind).size(), nodeOutputSpecs(n.kind).size()), 1);
            return headH + static_cast<f32>(rows) * rowH + 8.0f * z;
        };

        auto findPinPos = [&](u32 nodeId, u32 slot, bool isOut, Vec2& outPos) -> bool {
            for (const PinPos& p : allPins)
            {
                if (p.nodeId == nodeId && p.slot == slot && p.isOutput == isOut) { outPos = p.pos; return true; }
            }
            return false;
        };

        // Precompute pin positions
        for (const MatGraphNode& n : graph->nodes)
        {
            const Vec2 sp = toScreen(n.pos);
            const f32 nodeW = nodeWidth(n);
            const auto ins = nodeInputSpecs(n.kind);
            const auto outs = nodeOutputSpecs(n.kind);
            for (u32 s = 0; s < static_cast<u32>(ins.size()); ++s)
                allPins.push_back({ n.id, s, false, ins[s].type, { sp.x, sp.y + headH + (s + 0.5f) * rowH + 3.0f * z } });
            for (u32 s = 0; s < static_cast<u32>(outs.size()); ++s)
                allPins.push_back({ n.id, s, true, outs[s].type, { sp.x + nodeW, sp.y + headH + (s + 0.5f) * rowH + 3.0f * z } });
        }

        // Draw existing links (cubic Beziers)
        for (const MatGraphLink& l : graph->links)
        {
            Vec2 a{}, b{};
            if (findPinPos(l.fromNode, l.fromSlot, true, a) && findPinPos(l.toNode, l.toSlot, false, b))
            {
                drawBezier(dl, a, b, rgba(220, 175, 85, 220), 2.2f * st.scale);
            }
        }

        // Draw in-progress wire drag
        if (m_graphDragPinNode != 0)
        {
            Vec2 start{};
            if (findPinPos(m_graphDragPinNode, m_graphDragPinSlot, true, start))
            {
                drawBezier(dl, start, { in.mouseX, in.mouseY }, st.accent, 2.4f * st.scale);
            }
        }

        // Draw nodes + handle node/pin interaction
        const Vec2 mouse{ in.mouseX, in.mouseY };
        bool handledClick = false;
        for (MatGraphNode& n : graph->nodes)
        {
            const Vec2 sp = toScreen(n.pos);
            const f32 nh = nodeHeight(n);
            const f32 nodeW = nodeWidth(n);
            const Rect nr{ sp.x, sp.y, nodeW, nh };
            const Rect hr{ sp.x, sp.y, nodeW, headH };
            const bool sel = (n.id == m_selectedGraphNode);

            dl.rectFilled(nr, rgba(34, 36, 43, 240));
            dl.rectFilled(hr, nodeHeaderColor(n.kind));
            dl.rect(nr, sel ? st.accent : rgba(72, 76, 88), sel ? 2.0f : 1.0f);
            m_ui.drawText(dl, { hr.x + 6.0f * z, hr.y + 3.0f * z }, n.title.empty() ? nodeKindName(n.kind) : n.title, rgba(245, 245, 248), hr.right() - 4.0f);

            const auto ins  = nodeInputSpecs(n.kind);
            const auto outs = nodeOutputSpecs(n.kind);
            for (u32 s = 0; s < static_cast<u32>(ins.size()); ++s)
            {
                const Vec2 pp{ sp.x, sp.y + headH + (s + 0.5f) * rowH + 3.0f * z };
                const bool phov = canvasHovered && (mouse - pp).length() < pinR * 1.9f;
                dl.circleFilled(pp, phov ? pinR * 1.3f : pinR, pinColor(ins[s].type), 12);
                m_ui.drawText(dl, { pp.x + labelPad, pp.y - lineH * 0.5f }, ins[s].name, st.textDim, sp.x + nodeW - labelPad);
                if (phov && in.mousePressed[1])
                {
                    beginEdit("Disconnect Link");
                    std::erase_if(graph->links, [&](const MatGraphLink& l) { return l.toNode == n.id && l.toSlot == s; });
                    graph->dirty = true; ++graph->revision;
                    handledClick = true;
                }
                if (phov && in.mouseReleased[0] && m_graphDragPinNode != 0 && m_graphDragPinNode != n.id)
                {
                    beginEdit("Connect Graph Link");
                    std::erase_if(graph->links, [&](const MatGraphLink& l) { return l.toNode == n.id && l.toSlot == s; });
                    graph->links.push_back({ graph->nextId++, m_graphDragPinNode, m_graphDragPinSlot, n.id, s });
                    graph->dirty = true; ++graph->revision;
                    m_graphDragPinNode = 0;
                    handledClick = true;
                }
            }
            for (u32 s = 0; s < static_cast<u32>(outs.size()); ++s)
            {
                const Vec2 pp{ sp.x + nodeW, sp.y + headH + (s + 0.5f) * rowH + 3.0f * z };
                const bool phov = canvasHovered && (mouse - pp).length() < pinR * 1.9f;
                dl.circleFilled(pp, phov ? pinR * 1.3f : pinR, pinColor(outs[s].type), 12);
                const f32 tw = m_ui.textWidth(outs[s].name);
                m_ui.drawText(dl, { pp.x - tw - labelPad, pp.y - lineH * 0.5f }, outs[s].name, st.textDim);
                if (phov && in.mousePressed[0] && !handledClick)
                {
                    m_graphDragPinNode = n.id;
                    m_graphDragPinSlot = s;
                    handledClick = true;
                }
            }

            if (canvasHovered && !handledClick && in.mousePressed[0] && nr.contains(in.mouseX, in.mouseY) && !in.alt)
            {
                m_selectedGraphNode = n.id;
                m_graphDragNode = n.id;
                handledClick = true;
            }
            if (m_graphDragNode == n.id && in.mouseDown[0])
            {
                n.pos.x += in.rawDeltaX / z;
                n.pos.y += in.rawDeltaY / z;
            }
        }

        if (!in.mouseDown[0])
        {
            m_graphDragNode = 0;
            m_graphDragPinNode = 0;
        }
        dl.rect(canvas, st.border);
        dl.popClip();

        // ---- Right side strip: Node properties or generated HLSL preview --------------
        if (sideW > 0.0f)
        {
            m_ui.beginPanel("##mgSide", side, true, st.panelBg);
            if (m_showGraphHlsl)
            {
                m_ui.heading("Generated HLSL");
                if (graph->generatedHlsl.empty())
                {
                    std::string hlsl, err;
                    (void)generateMaterialGraphHlsl(*graph, *m_assets, hlsl, err);
                }
                m_ui.textDim(graph->generatedHlsl);
            }
            else if (m_selectedGraphNode != 0)
            {
                auto it = std::find_if(graph->nodes.begin(), graph->nodes.end(),
                    [&](const MatGraphNode& n) { return n.id == m_selectedGraphNode; });
                if (it != graph->nodes.end())
                {
                    MatGraphNode& n = *it;
                    m_ui.heading(nodeKindName(n.kind));
                    bool changed = false;
                    if (n.kind == MatNodeKind::ConstantFloat || n.kind == MatNodeKind::Time ||
                        n.kind == MatNodeKind::Fresnel || n.kind == MatNodeKind::Checker ||
                        n.kind == MatNodeKind::Noise2D || n.kind == MatNodeKind::Power ||
                        n.kind == MatNodeKind::Add || n.kind == MatNodeKind::Subtract ||
                        n.kind == MatNodeKind::Multiply || n.kind == MatNodeKind::Lerp)
                    {
                        changed |= m_ui.dragFloat("Scalar / Param", n.scalar, 0.02f, -100.0f, 100.0f, "{:.3f}");
                    }
                    if (n.kind == MatNodeKind::ConstantVec3)
                    {
                        changed |= m_ui.colorEdit("Color / Vec3", n.vec3);
                    }
                    if (n.kind == MatNodeKind::TextureSample)
                    {
                        changed |= drawAssetPicker("Texture", n.texture, reflect::AssetKind::Texture);
                    }
                    if (changed)
                    {
                        beginEdit("Edit Graph Node");
                        graph->dirty = true;
                        ++graph->revision;
                    }
                    m_ui.spacing();
                    m_ui.textDim("Drag output pin -> input pin");
                    m_ui.textDim("Right-click input pin to unlink");
                    m_ui.textDim("MMB drag pan, wheel zoom");
                }
            }
            m_ui.endPanel();
        }
    }
}
