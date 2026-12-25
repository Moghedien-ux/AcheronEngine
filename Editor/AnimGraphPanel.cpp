// Acheron Studio — Animation Graph Editor tab (T22.4).
// Reuses GraphCanvas.h (shared with LogicGraphPanel) for pan/zoom canvas, arrows/wires,
// undo/redo, copy/paste, and search. Supports state machines, double-click 1D/2D blend
// space editing with draggable points and live markers, layers, parameter preview sliders,
// live character state/transition diagnostics, and hot-reload on edit/save.
#include "EditorApp.h"
#include <Acheron/Anim/AnimGraphAsset.h>
#include <Acheron/Core/Logger.h>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <unordered_map>

namespace acheron::editor
{
    using namespace anim;
    using ui::Rect;
    using ui::rgba;

    namespace
    {
        u32 stateHeaderColor(AnimStateKind kind) noexcept
        {
            switch (kind)
            {
                case AnimStateKind::Empty:    return rgba(74, 78, 88);
                case AnimStateKind::Clip:     return rgba(48, 86, 134);
                case AnimStateKind::Blend1D:  return rgba(98, 62, 136);
                case AnimStateKind::Blend2D:  return rgba(120, 56, 126);
                case AnimStateKind::SubGraph: return rgba(132, 92, 42);
                case AnimStateKind::Match:    return rgba(40, 116, 122);
            }
            return rgba(60, 82, 118);
        }

        std::string uniqueName(const std::vector<std::string>& existing, const std::string& base)
        {
            auto has = [&](const std::string& s) {
                return std::find(existing.begin(), existing.end(), s) != existing.end();
            };
            if (!has(base)) return base;
            for (u32 i = 2; i < 9999; ++i)
            {
                const std::string cand = std::format("{}{}", base, i);
                if (!has(cand)) return cand;
            }
            return base + "_new";
        }

        // Clamps a ray from center `c` of rect `r` to its border toward `target`.
        Vec2 rectEdgePoint(const Rect& r, Vec2 target) noexcept
        {
            const Vec2 c{ r.x + r.w * 0.5f, r.y + r.h * 0.5f };
            const Vec2 d = target - c;
            const f32 ax = std::abs(d.x), ay = std::abs(d.y);
            if (ax < 1e-4f && ay < 1e-4f) return c;
            const f32 hw = r.w * 0.5f, hh = r.h * 0.5f;
            const f32 tx = ax > 1e-4f ? hw / ax : 1e9f;
            const f32 ty = ay > 1e-4f ? hh / ay : 1e9f;
            const f32 t = (std::min)(tx, ty);
            return c + d * t;
        }
    }

    // ---- Opening, applying, undoing, saving -----------------------------------------
    void EditorApp::openAnimGraph(const std::string& path)
    {
        AnimGraphView& v = m_animGraph;
        m_bottomTab = kAnimGraphTab;
        m_bottomHeight = (std::max)(m_bottomHeight, 420.0f * m_ui.style().scale);
        if (v.path == path && v.assetId != 0) return;

        const u64 id = m_assets->resolve(path, reflect::AssetKind::AnimGraph);
        const content::AnimGraphAsset* ga = m_assets->animGraph(id);
        if (!ga) { notify(std::format("Cannot open animation graph '{}'", path)); return; }

        AnimGraphView next;
        next.nav.large         = v.nav.large;
        next.copiedStates      = std::move(v.copiedStates);
        next.copiedTransitions = std::move(v.copiedTransitions);
        v = std::move(next);

        v.path    = ga->path;
        v.assetId = ga->id;
        v.error   = ga->compileError;
        if (!readAnimGraph(ga->json, v.doc, v.error))
        {
            v.doc = makeStarterAnimGraph(ga->name);
        }
        v.history.reset(writeAnimGraph(v.doc, true));
        applyAnimGraph();
    }

    void EditorApp::applyAnimGraph()
    {
        AnimGraphView& v = m_animGraph;
        v.error.clear();
        if (v.assetId == 0) return;
        std::string err;
        if (!updateAnimGraphAsset(*m_assets, v.assetId, v.history.text, err))
            v.error = err;
    }

    void EditorApp::animGraphEdited(bool newStep)
    {
        AnimGraphView& v = m_animGraph;
        std::string text = writeAnimGraph(v.doc, true);
        if (!v.history.push(std::move(text), newStep)) return;
        applyAnimGraph();
    }

    void EditorApp::animGraphUndo(bool back)
    {
        AnimGraphView& v = m_animGraph;
        if (!v.history.step(back)) return;
        std::string err;
        (void)readAnimGraph(v.history.text, v.doc, err);
        if (v.activeLayer >= v.doc.layers.size()) v.activeLayer = 0;
        v.selectedStates.clear();
        v.selectedTransition = 0;
        v.editingBlendState  = 0;
        applyAnimGraph();
    }

    void EditorApp::saveAnimGraph()
    {
        AnimGraphView& v = m_animGraph;
        if (v.path.empty()) return;
        const std::string disk = m_assets->contentRoot() + v.path;
        if (!graphWriteFileAtomic(disk, v.history.text))
        {
            notify(std::format("Cannot write {}", v.path));
            return;
        }
        v.history.onDisk = v.history.text;
        if (content::AnimGraphAsset* ga = m_assets->animGraph(v.assetId))
        {
            ga->filePath = disk;
            std::error_code ec;
            ga->lastWrite   = std::filesystem::last_write_time(disk, ec);
            ga->hasFileTime = !ec;
        }
        notify(std::format("Saved {}", v.path));
    }

    u64 EditorApp::createNewAnimGraph(const std::string& wantedName)
    {
        std::vector<std::string> existing;
        for (u64 id : m_assets->animGraphs()) existing.push_back(m_assets->nameOf(id));
        const std::string name = uniqueName(existing, wantedName.empty() ? "NewAnimGraph" : wantedName);
        const std::string relPath = "Content/Animations/" + name + kAnimGraphExtension;
        const std::string disk    = m_assets->contentRoot() + relPath;
        const AnimGraphDoc doc    = makeStarterAnimGraph(name);
        if (!saveAnimGraphFile(disk, doc))
        {
            notify(std::format("Cannot create {}", relPath));
            return 0;
        }
        const u64 id = loadAnimGraphFile(*m_assets, relPath);
        if (id) openAnimGraph(relPath);
        return id;
    }

    // ---- Main Animation Graph Tab ---------------------------------------------------
    void EditorApp::drawAnimGraphPanel(const Rect&)
    {
        const ui::Style& st = m_ui.style();
        const platform::InputState& in = m_ui.input();
        AnimGraphView& v = m_animGraph;
        const Vec2 mouse{ in.mouseX, in.mouseY };
        const f32 s = st.scale;

        // Pick a default open graph if none open yet
        if (v.path.empty() && !m_assets->animGraphs().empty())
        {
            const u64 heroId = content::AssetDatabase::idFromPath(kHeroLocomotionGraphPath);
            const u64 pick = m_assets->animGraph(heroId) ? heroId : m_assets->animGraphs().front();
            openAnimGraph(m_assets->pathOf(pick));
        }

        // Sync if hot-reloaded from disk externally while clean in editor
        if (const content::AnimGraphAsset* ga = v.assetId ? m_assets->animGraph(v.assetId) : nullptr)
        {
            if (!v.history.dirty() && ga->json != v.history.text && !ga->json.empty())
            {
                AnimGraphDoc reloaded;
                std::string err;
                if (readAnimGraph(ga->json, reloaded, err))
                {
                    v.doc = std::move(reloaded);
                    v.history.reset(writeAnimGraph(v.doc, true));
                    v.error = ga->compileError;
                }
            }
        }

        // ---- Toolbar ----
        std::vector<std::string> paths, names;
        for (const u64 id : m_assets->animGraphs())
        {
            if (const content::AnimGraphAsset* g = m_assets->animGraph(id))
            {
                paths.push_back(g->path);
                names.push_back(g->name + (g->path == v.path && v.history.dirty() ? " *" : ""));
            }
        }
        i32 curGraph = static_cast<i32>(std::find(paths.begin(), paths.end(), v.path) - paths.begin());
        if (paths.empty() || curGraph >= static_cast<i32>(paths.size()))
        {
            paths.insert(paths.begin(), "");
            names.insert(names.begin(), "Open an animation graph...");
            curGraph = 0;
        }
        {
            const Rect cr = m_ui.allocate(200.0f * s, m_ui.frameHeight());
            m_ui.beginPanel("##agComboWrap", { cr.x - st.padding, cr.y - st.padding, cr.w + st.padding * 2, cr.h + st.padding * 2 }, false, 0);
            const bool changed = m_ui.combo("##agSelect", curGraph, names);
            m_ui.endPanel();
            if (changed && curGraph >= 0 && !paths[static_cast<usize>(curGraph)].empty())
            {
                openAnimGraph(paths[static_cast<usize>(curGraph)]);
                return;
            }
        }
        m_ui.sameLine(4);
        if (m_ui.button("New##animGraph")) { (void)createNewAnimGraph("NewAnimGraph"); return; }
        m_ui.tooltip("Create a new .achanimgraph in Content/Animations");
        if (v.path.empty() || v.doc.layers.empty())
        {
            m_ui.textWrapped("Create or select an Animation Graph (.achanimgraph) to edit states, blend spaces, layers, and transitions.", st.textDim);
            return;
        }

        if (v.activeLayer >= v.doc.layers.size()) v.activeLayer = 0;
        AnimGraphLayerDef& layer = v.doc.layers[v.activeLayer];

        m_ui.sameLine(4);
        if (m_ui.button("Save##animGraph")) saveAnimGraph();
        m_ui.tooltip("Save .achanimgraph (Ctrl+S)");
        m_ui.sameLine(4);
        bool openAdd = false;
        if (v.editingBlendState != 0)
        {
            if (m_ui.button("Back to States##animGraph")) { v.editingBlendState = 0; v.selectedSample = -1; }
            m_ui.tooltip("Return from Blend Space editor to the State Machine canvas");
        }
        else
        {
            if (m_ui.button("Add State##animGraph")) openAdd = true;
            m_ui.tooltip("Add a new state or search existing states (right-click canvas)");
            m_ui.sameLine(4);
            if (m_ui.button("Show All##animGraph")) v.nav.fit = 2;
            m_ui.tooltip("Frame all states (F)");
        }
        m_ui.sameLine(4);
        if (m_ui.button(v.nav.large ? "Smaller##animGraph" : "Larger##animGraph")) { v.nav.large = !v.nav.large; v.nav.fit = 2; }
        m_ui.tooltip("Expand Animation Graph panel");

        // Layer quick-selector pills right on the toolbar
        if (v.doc.layers.size() > 1)
        {
            m_ui.sameLine(12);
            std::vector<std::string> layerNames;
            for (const auto& l : v.doc.layers) layerNames.push_back("Layer: " + l.name);
            i32 shown = static_cast<i32>(v.activeLayer);
            const Rect lr = m_ui.allocate(150.0f * s, m_ui.frameHeight());
            m_ui.beginPanel("##agLayerWrap", { lr.x - st.padding, lr.y - st.padding, lr.w + st.padding * 2, lr.h + st.padding * 2 }, false, 0);
            if (m_ui.combo("##agLayer", shown, layerNames) && shown >= 0)
            {
                v.activeLayer        = static_cast<usize>(shown);
                v.selectedStates.clear();
                v.selectedTransition = 0;
                v.editingBlendState  = 0;
                v.nav.fit            = 2;
            }
            m_ui.endPanel();
        }

        // ---- Find watched entity playing this graph ----
        const AnimGraphPlayer* livePlayer = nullptr;
        world::SkinnedMeshComponent* liveMesh = nullptr;
        v.watchedEntity = ecs::kNullEntity;
        auto tryWatch = [&](ecs::EntityId e) -> bool {
            if (!m_scene.isValid(e)) return false;
            auto checkEnt = [&](ecs::EntityId cand) -> bool {
                if (auto* sk = m_scene.registry().tryGet<world::SkinnedMeshComponent>(cand))
                {
                    const AnimGraphPlayer* gp = inspectEntityAnimGraph(*sk);
                    if (sk->animGraph.id == v.assetId || (gp && gp->graphId == v.assetId))
                    {
                        livePlayer      = gp;
                        liveMesh        = sk;
                        v.watchedEntity = cand;
                        return true;
                    }
                }
                return false;
            };
            if (checkEnt(e)) return true;
            for (ecs::EntityId c : m_scene.childrenOf(e)) if (checkEnt(c)) return true;
            return false;
        };
        if (!tryWatch(m_selected))
        {
            m_scene.registry().each<world::SkinnedMeshComponent>([&](ecs::EntityId e, world::SkinnedMeshComponent&) {
                if (!liveMesh) (void)tryWatch(e);
            });
        }

        // ---- Layout: Canvas (left) + Side Panel (right) ----
        const Rect body = m_ui.contentRegion();
        const f32 sideW = (std::min)(300.0f * s, body.w * 0.40f);
        const Rect canvas{ body.x, body.y, (std::max)(80.0f, body.w - sideW - 6.0f), (std::max)(60.0f, body.h) };
        const Rect side{ canvas.right() + 6.0f, body.y, sideW, canvas.h };
        m_ui.mark("animCanvas", canvas);

        // ---- Blend Space Sub-View OR State Machine Canvas ----
        if (v.editingBlendState != 0)
        {
            AnimGraphStateDef* bsState = v.doc.findState(v.activeLayer, v.editingBlendState);
            if (!bsState || (bsState->kind != AnimStateKind::Blend1D && bsState->kind != AnimStateKind::Blend2D))
            {
                v.editingBlendState = 0;
            }
            else
            {
                drawAnimBlendSpaceCanvas(canvas, *bsState, livePlayer);
                drawAnimGraphSide(side, livePlayer, liveMesh);
                return;
            }
        }

        // ---- State Machine Canvas ----
        const f32 lineH = m_font.lineHeight(), headH = lineH * 1.6f;
        const auto stateSize = [&](const AnimGraphStateDef& sd) -> Vec2 {
            const std::string sub = sd.kind == AnimStateKind::Clip
                ? (sd.clipPath.empty() ? "(no clip)" : std::filesystem::path(sd.clipPath).stem().string())
                : (sd.kind == AnimStateKind::Blend1D ? std::format("1D ({})", sd.paramX)
                : (sd.kind == AnimStateKind::Blend2D ? std::format("2D ({}, {})", sd.paramX, sd.paramY)
                : (sd.kind == AnimStateKind::Match ? std::format("matches {} clips", sd.matchClips.size())
                : stateKindName(sd.kind))));
            const f32 w = (std::max)({ 136.0f * s, m_ui.textWidth(sd.name) + 46.0f * s, m_ui.textWidth(sub) + 24.0f * s });
            const f32 h = headH + lineH * (sd.syncGroup.empty() ? 1.55f : 2.35f) + 6.0f * s;
            return { w, h };
        };

        // Any State special virtual node position
        Vec2 anyPos{ -120.0f, 30.0f };
        if (!layer.states.empty())
        {
            f32 minX = 1e9f, minY = 1e9f;
            for (const auto& sd : layer.states) { minX = (std::min)(minX, sd.pos.x); minY = (std::min)(minY, sd.pos.y); }
            anyPos = { minX, minY - 95.0f };
        }
        const Vec2 anySize{ 126.0f * s, headH + lineH * 0.9f };

        if (v.nav.fit && !layer.states.empty() && canvas.h > 60.0f)
        {
            Vec2 lo = anyPos, hi = anyPos + anySize * (1.0f / s);
            for (const auto& sd : layer.states)
            {
                const Vec2 sz = stateSize(sd) * (1.0f / s);
                lo = { (std::min)(lo.x, sd.pos.x), (std::min)(lo.y, sd.pos.y) };
                hi = { (std::max)(hi.x, sd.pos.x + sz.x), (std::max)(hi.y, sd.pos.y + sz.y) };
            }
            v.nav.fitBounds(canvas, s, lo, hi, 32.0f, 1.0f);
            --v.nav.fit;
        }

        const bool over = m_ui.isHovering(canvas) && !m_ui.anyItemActive();
        if (in.mousePressed[0] || in.mousePressed[1]) v.nav.hasKeys = over;
        const f32 z = v.nav.zoom * s;

        auto boxOf = [&](const AnimGraphStateDef& sd) -> Rect {
            const Vec2 p = v.nav.toScreen(canvas, s, sd.pos);
            const Vec2 sz = stateSize(sd) * v.nav.zoom;
            return { p.x, p.y, sz.x, sz.y };
        };
        auto anyRect = [&]() -> Rect {
            const Vec2 p = v.nav.toScreen(canvas, s, anyPos);
            const Vec2 sz = anySize * v.nav.zoom;
            return { p.x, p.y, sz.x, sz.y };
        };
        auto outHandleOf = [&](const Rect& r) -> Vec2 { return { r.right(), r.y + r.h * 0.5f }; };

        if (over && in.wheel != 0.0f) v.nav.handleZoom(canvas, s, mouse, in.wheel);

        // Hit-test states, out-handles, Any State, and transitions
        u32 hoverState = 0;
        bool hoverAny = false;
        bool hoverHandle = false;
        u32 hoverTransition = 0;
        std::unordered_map<std::string, Rect> stateRects;
        for (const auto& sd : layer.states) stateRects[sd.name] = boxOf(sd);
        const Rect rAny = anyRect();

        if (over || v.drag == AnimGraphView::Drag::Transition)
        {
            const f32 handleR = (std::max)(9.0f * z, 7.0f);
            if ((outHandleOf(rAny) - mouse).length() <= handleR) { hoverAny = true; hoverHandle = true; }
            else if (rAny.contains(mouse.x, mouse.y)) hoverAny = true;

            for (const auto& sd : layer.states)
            {
                const Rect r = stateRects[sd.name];
                if ((outHandleOf(r) - mouse).length() <= handleR) { hoverState = sd.id; hoverHandle = true; hoverAny = false; }
                else if (r.contains(mouse.x, mouse.y)) { hoverState = sd.id; hoverHandle = false; hoverAny = false; }
            }
            if (hoverState == 0 && !hoverAny)
            {
                f32 bestDist = 9.0f * s;
                for (const auto& tr : layer.transitions)
                {
                    const bool isAny = tr.fromState.empty() || tr.fromState == "*";
                    const auto toIt = stateRects.find(tr.toState);
                    if (toIt == stateRects.end()) continue;
                    const Rect* fromR = isAny ? &rAny : (stateRects.contains(tr.fromState) ? &stateRects[tr.fromState] : nullptr);
                    if (!fromR) continue;
                    const Rect& toR = toIt->second;
                    const bool hasReverse = !isAny && std::any_of(layer.transitions.begin(), layer.transitions.end(),
                        [&](const AnimGraphTransitionDef& o) { return o.fromState == tr.toState && o.toState == tr.fromState; });
                    const Vec2 a = rectEdgePoint(*fromR, { toR.x + toR.w * 0.5f, toR.y + toR.h * 0.5f });
                    const Vec2 b = rectEdgePoint(toR, { fromR->x + fromR->w * 0.5f, fromR->y + fromR->h * 0.5f });
                    Vec2 dir = b - a;
                    const f32 len = dir.length();
                    Vec2 perp = len > 1e-3f ? Vec2{ -dir.y / len, dir.x / len } : Vec2{};
                    const f32 off = hasReverse ? 6.0f * s : 0.0f;
                    const f32 d = graphDistToSegment(mouse, a + perp * off, b + perp * off);
                    if (d < bestDist) { bestDist = d; hoverTransition = tr.id; }
                }
            }
        }

        // Mouse interactions
        using Drag = AnimGraphView::Drag;
        if (over && in.mousePressed[0])
        {
            v.dragStart = mouse;
            v.moved     = {};
            if (hoverHandle && (hoverState != 0 || hoverAny))
            {
                v.drag = Drag::Transition;
                v.transFromState = hoverAny ? "*" : v.doc.findState(v.activeLayer, hoverState)->name;
            }
            else if (hoverState != 0)
            {
                if (in.mouseDoubleClicked[0])
                {
                    if (const AnimGraphStateDef* sd = v.doc.findState(v.activeLayer, hoverState))
                    {
                        if (sd->kind == AnimStateKind::Blend1D || sd->kind == AnimStateKind::Blend2D)
                        {
                            v.editingBlendState = sd->id;
                            v.selectedSample    = -1;
                        }
                    }
                }
                v.selectedTransition = 0;
                if (in.shift || in.ctrl) { if (!v.selectedStates.erase(hoverState)) v.selectedStates.insert(hoverState); }
                else if (!v.selectedStates.contains(hoverState)) v.selectedStates = { hoverState };
                v.sideTab = 0;
                v.drag = Drag::Nodes;
            }
            else if (hoverTransition != 0)
            {
                v.selectedStates.clear();
                v.selectedTransition = hoverTransition;
                v.sideTab = 0;
            }
            else
            {
                v.drag = Drag::Box;
                if (!in.shift && !in.ctrl) { v.selectedStates.clear(); v.selectedTransition = 0; }
            }
        }
        else if (over && (in.mousePressed[1] || in.mousePressed[2]))
        {
            v.drag = Drag::Pan;
            v.dragStart = mouse;
            v.moved = {};
        }

        const Vec2 delta = v.drag == Drag::None ? Vec2{} : mouse - v.dragStart - v.moved;
        v.moved = v.moved + delta;
        if (v.drag == Drag::Pan)
        {
            v.nav.pan = v.nav.pan + delta * (1.0f / z);
            if (!in.mouseDown[1] && !in.mouseDown[2])
            {
                v.drag = Drag::None;
                if (in.mouseReleased[1] && v.moved.length() < 4.0f)
                {
                    openAdd = true;
                    v.addAt = v.nav.toGraph(canvas, s, mouse);
                }
            }
        }
        else if (v.drag == Drag::Nodes)
        {
            if (v.moved.length() > 3.0f)
                for (u32 id : v.selectedStates)
                    if (AnimGraphStateDef* sd = v.doc.findState(v.activeLayer, id))
                        sd->pos = sd->pos + delta * (1.0f / z);
            if (!in.mouseDown[0]) { v.drag = Drag::None; animGraphEdited(); }
        }
        else if (v.drag == Drag::Box && !in.mouseDown[0])
        {
            v.drag = Drag::None;
            const Rect pick{ (std::min)(mouse.x, v.dragStart.x), (std::min)(mouse.y, v.dragStart.y), std::abs(v.moved.x), std::abs(v.moved.y) };
            if (v.moved.length() > 3.0f)
                for (const auto& sd : layer.states)
                    if (const Rect b = stateRects[sd.name]; b.x < pick.right() && b.right() > pick.x && b.y < pick.bottom() && b.bottom() > pick.y)
                        v.selectedStates.insert(sd.id);
        }
        else if (v.drag == Drag::Transition && !in.mouseDown[0])
        {
            v.drag = Drag::None;
            if (hoverState != 0)
            {
                if (const AnimGraphStateDef* toSt = v.doc.findState(v.activeLayer, hoverState))
                {
                    AnimGraphTransitionDef tr{};
                    tr.id        = v.doc.nextId++;
                    tr.fromState = v.transFromState;
                    tr.toState   = toSt->name;
                    tr.condition = v.doc.parameters.empty() ? "true" : (v.doc.parameters[0].name + " > 0.5");
                    tr.duration  = 0.20f;
                    tr.curve     = AnimTransitionCurve::Inertial;
                    const u32 tid = tr.id;
                    layer.transitions.push_back(std::move(tr));
                    v.selectedStates.clear();
                    v.selectedTransition = tid;
                    v.sideTab = 0;
                    animGraphEdited();
                }
            }
        }

        // Keyboard shortcuts
        auto removeSelection = [&] {
            if (v.selectedTransition != 0)
            {
                std::erase_if(layer.transitions, [&](const AnimGraphTransitionDef& t) { return t.id == v.selectedTransition; });
                v.selectedTransition = 0;
                animGraphEdited();
                return;
            }
            if (v.selectedStates.empty()) return;
            std::set<std::string> doomed;
            for (const auto& sd : layer.states) if (v.selectedStates.contains(sd.id)) doomed.insert(sd.name);
            if (doomed.size() >= layer.states.size()) { notify("A layer must keep at least one state"); return; }
            std::erase_if(layer.states, [&](const AnimGraphStateDef& sd) { return v.selectedStates.contains(sd.id); });
            std::erase_if(layer.transitions, [&](const AnimGraphTransitionDef& t) { return doomed.contains(t.fromState) || doomed.contains(t.toState); });
            if (doomed.contains(layer.entryState) && !layer.states.empty()) layer.entryState = layer.states.front().name;
            v.selectedStates.clear();
            animGraphEdited();
        };
        auto copySelection = [&] {
            v.copiedStates.clear();
            v.copiedTransitions.clear();
            std::set<std::string> namesCopied;
            for (const auto& sd : layer.states) if (v.selectedStates.contains(sd.id)) { v.copiedStates.push_back(sd); namesCopied.insert(sd.name); }
            for (const auto& tr : layer.transitions) if (namesCopied.contains(tr.fromState) && namesCopied.contains(tr.toState)) v.copiedTransitions.push_back(tr);
        };
        auto pasteSelection = [&](Vec2 shift) {
            if (v.copiedStates.empty()) return;
            std::vector<std::string> existing;
            for (const auto& sd : layer.states) existing.push_back(sd.name);
            std::unordered_map<std::string, std::string> renamed;
            v.selectedStates.clear();
            for (AnimGraphStateDef sd : v.copiedStates)
            {
                const std::string oldName = sd.name;
                sd.id      = v.doc.nextId++;
                sd.name    = uniqueName(existing, oldName);
                sd.isEntry = false;
                sd.pos     = sd.pos + shift;
                existing.push_back(sd.name);
                renamed[oldName] = sd.name;
                v.selectedStates.insert(sd.id);
                layer.states.push_back(std::move(sd));
            }
            for (AnimGraphTransitionDef tr : v.copiedTransitions)
            {
                tr.id        = v.doc.nextId++;
                tr.fromState = renamed[tr.fromState];
                tr.toState   = renamed[tr.toState];
                layer.transitions.push_back(std::move(tr));
            }
            animGraphEdited();
        };

        if (v.nav.hasKeys && !m_ui.wantsKeyboard() && !m_flying)
        {
            if (in.ctrl && in.pressed('Z')) animGraphUndo(!in.shift);
            else if (in.ctrl && in.pressed('Y')) animGraphUndo(false);
            else if (in.ctrl && in.pressed('S')) saveAnimGraph();
            else if (in.ctrl && in.pressed('A')) for (const auto& sd : layer.states) v.selectedStates.insert(sd.id);
            else if (in.ctrl && in.pressed('C')) copySelection();
            else if (in.ctrl && in.pressed('X')) { copySelection(); removeSelection(); }
            else if (in.ctrl && in.pressed('V')) pasteSelection({ 36.0f, 36.0f });
            else if (in.ctrl && in.pressed('D')) { copySelection(); pasteSelection({ 36.0f, 36.0f }); }
            else if (in.ctrl && in.pressed('F')) { openAdd = true; v.addAt = v.nav.toGraph(canvas, s, { canvas.x + canvas.w * 0.45f, canvas.y + canvas.h * 0.45f }); }
            else if (in.pressed(VK_DELETE)) removeSelection();
            else if (!in.ctrl && in.pressed('F')) v.nav.fit = 2;
        }

        // ---- Draw Canvas ----
        ui::DrawList& dl = m_ui.draw();
        dl.pushClip(canvas);
        v.nav.drawGrid(dl, canvas, s, 32.0f);

        const CompiledAnimGraph* compiled = (livePlayer && livePlayer->graph) ? livePlayer->graph.get()
            : (m_assets->animGraph(v.assetId) ? m_assets->animGraph(v.assetId)->compiled.get() : nullptr);
        const AnimGraphLayerRuntime* liveLayer = (livePlayer && livePlayer->graph && v.activeLayer < livePlayer->layers.size())
            ? &livePlayer->layers[v.activeLayer] : nullptr;
        const std::string liveStateName = (livePlayer && v.activeLayer < livePlayer->layers.size())
            ? std::string(livePlayer->currentStateName(static_cast<u32>(v.activeLayer))) : std::string{};

        // Draw transitions
        for (const auto& tr : layer.transitions)
        {
            const bool isAny = tr.fromState.empty() || tr.fromState == "*";
            const auto toIt = stateRects.find(tr.toState);
            if (toIt == stateRects.end()) continue;
            const Rect* fromR = isAny ? &rAny : (stateRects.contains(tr.fromState) ? &stateRects[tr.fromState] : nullptr);
            if (!fromR) continue;
            const Rect& toR = toIt->second;

            const bool hasReverse = !isAny && std::any_of(layer.transitions.begin(), layer.transitions.end(),
                [&](const AnimGraphTransitionDef& o) { return o.fromState == tr.toState && o.toState == tr.fromState; });
            const Vec2 a = rectEdgePoint(*fromR, { toR.x + toR.w * 0.5f, toR.y + toR.h * 0.5f });
            const Vec2 b = rectEdgePoint(toR, { fromR->x + fromR->w * 0.5f, fromR->y + fromR->h * 0.5f });

            f32 prog = -1.0f;
            if (liveLayer && compiled && liveLayer->inTransition && liveLayer->activeTransitionIdx < compiled->transitions.size())
            {
                if (compiled->transitions[liveLayer->activeTransitionIdx].authorId == tr.id)
                    prog = std::clamp(liveLayer->transitionElapsed / (std::max)(liveLayer->transitionDuration, 1e-4f), 0.0f, 1.0f);
            }
            const bool sel = (tr.id == v.selectedTransition);
            const bool hov = (tr.id == hoverTransition);
            const u32 col = prog >= 0.0f ? rgba(110, 240, 150)
                          : (sel ? rgba(255, 205, 85) : (hov ? rgba(185, 220, 255) : (isAny ? rgba(95, 195, 210, 185) : rgba(170, 180, 200, 185))));
            drawGraphDirectedArrow(dl, a, b, col, (sel || prog >= 0.0f ? 2.6f : 1.8f) * (std::max)(v.nav.zoom, 0.7f),
                                   7.0f * (std::max)(v.nav.zoom, 0.55f) * s, hasReverse ? 6.0f * s : 0.0f, prog);
        }

        // Dragging new transition arrow
        if (v.drag == Drag::Transition)
        {
            const Rect* fromR = (v.transFromState == "*" || v.transFromState.empty()) ? &rAny
                : (stateRects.contains(v.transFromState) ? &stateRects[v.transFromState] : nullptr);
            if (fromR) drawGraphDirectedArrow(dl, outHandleOf(*fromR), mouse, st.accent, 2.2f * s, 7.0f * s);
        }

        const bool readable = v.nav.zoom > 0.28f;
        const auto label = [&](Vec2 p, std::string_view t, u32 color, f32 until = 1e9f) {
            if (readable) m_ui.drawText(dl, p, t, color, until, v.nav.zoom);
        };

        // Draw Any State node
        dl.rectFilled(rAny, rgba(34, 42, 46));
        dl.rectFilled({ rAny.x, rAny.y, rAny.w, headH * v.nav.zoom }, rgba(42, 118, 128));
        dl.rect(rAny, hoverAny ? st.accent : rgba(78, 150, 160), hoverAny ? 2.0f : 1.0f);
        label({ rAny.x + 8.0f * z, rAny.y + (headH - lineH) * 0.5f * v.nav.zoom }, "Any State", rgba(244, 248, 252));
        dl.circleFilled(outHandleOf(rAny), 5.0f * (std::max)(z, 0.45f), rgba(100, 220, 235), 12);

        // Draw State nodes
        for (const auto& sd : layer.states)
        {
            const Rect r = stateRects[sd.name];
            m_ui.mark(std::format("state:{}", sd.name), r);
            if (r.right() < canvas.x || r.x > canvas.right() || r.bottom() < canvas.y || r.y > canvas.bottom()) continue;

            const bool isSel   = v.selectedStates.contains(sd.id);
            const bool isEntry = (sd.name == layer.entryState);
            const bool isLive  = (!liveStateName.empty() && sd.name == liveStateName);

            if (isLive) dl.rectFilled({ r.x - 4, r.y - 4, r.w + 8, r.h + 8 }, rgba(80, 230, 130, 110));
            dl.rectFilled(r, rgba(38, 40, 48));
            dl.rectFilled({ r.x, r.y, r.w, headH * v.nav.zoom }, stateHeaderColor(sd.kind));

            const std::string title = isEntry ? (sd.name + " [Entry]") : sd.name;
            label({ r.x + 8.0f * z, r.y + (headH - lineH) * 0.5f * v.nav.zoom }, title, rgba(245, 246, 250), r.right() - 8.0f * z);

            const std::string sub = sd.kind == AnimStateKind::Clip
                ? (sd.clipPath.empty() ? "(no clip)" : std::filesystem::path(sd.clipPath).stem().string())
                : (sd.kind == AnimStateKind::Blend1D ? std::format("{} clips: {}", sd.samples1D.size(), sd.paramX)
                : (sd.kind == AnimStateKind::Blend2D ? std::format("{} clips: {}, {}", sd.samples2D.size(), sd.paramX, sd.paramY)
                : (sd.kind == AnimStateKind::Match ? std::format("matches {} clips", sd.matchClips.size())
                : stateKindName(sd.kind))));
            label({ r.x + 8.0f * z, r.y + (headH + 4.0f) * v.nav.zoom }, sub, st.textDim, r.right() - 8.0f * z);
            if (!sd.syncGroup.empty())
                label({ r.x + 8.0f * z, r.y + (headH + lineH + 5.0f) * v.nav.zoom }, "Sync: " + sd.syncGroup, rgba(145, 200, 240), r.right() - 8.0f * z);

            // Live playback progress bar at bottom of active state
            if (isLive && liveLayer)
            {
                const f32 ph = std::clamp(liveLayer->normalizedTime, 0.0f, 1.0f);
                const f32 bh = (std::max)(4.0f * v.nav.zoom, 3.0f);
                dl.rectFilled({ r.x + 2, r.bottom() - bh - 2, (r.w - 4) * ph, bh }, rgba(100, 240, 145));
            }

            const u32 edge = isLive ? rgba(110, 245, 150) : (isSel ? rgba(120, 195, 255) : (isEntry ? rgba(95, 195, 125) : rgba(74, 78, 92)));
            dl.rect(r, edge, (isLive || isSel || isEntry) ? 2.0f : 1.0f);

            // Outgoing transition handle on right edge
            const Vec2 hPos = outHandleOf(r);
            const bool hHov = hoverHandle && hoverState == sd.id;
            dl.circleFilled(hPos, (hHov ? 6.5f : 4.5f) * (std::max)(z, 0.45f), hHov ? st.accent : rgba(210, 220, 235), 12);
        }

        if (v.drag == Drag::Box)
            dl.rect({ (std::min)(mouse.x, v.dragStart.x), (std::min)(mouse.y, v.dragStart.y), std::abs(v.moved.x), std::abs(v.moved.y) }, st.accent);

        // Status banner top-left of canvas
        std::string statusText;
        u32 statusCol = st.textDim;
        if (!v.error.empty())
        {
            statusText = "Error: " + v.error;
            statusCol  = rgba(245, 115, 95);
        }
        else if (livePlayer && liveLayer)
        {
            const std::string entName = m_scene.isValid(v.watchedEntity) ? std::string(m_scene.name(v.watchedEntity)) : "Character";
            statusText = std::format("Live: {} | State: {} ({:.0f}%){}",
                entName, liveStateName, liveLayer->normalizedTime * 100.0f,
                liveLayer->inTransition ? std::format(" [Transition {:.0f}%]", 100.0f * liveLayer->transitionElapsed / (std::max)(liveLayer->transitionDuration, 1e-4f)) : "");
            if (const u32 at = liveLayer->currentState; at < liveLayer->matches.size() && liveLayer->matches[at])  // T26.11
                if (const MatchRun& run = *liveLayer->matches[at]; run.set && run.clip >= 0)
                    if (const auto* clip = m_assets->animClip(run.set->clips[static_cast<usize>(run.clip)].id)) statusText = std::format("{}: {} {:.2f} s", entName, clip->name, run.time);
            statusCol = rgba(120, 235, 145);
        }
        else
        {
            statusText = std::format("{} states, {} transitions (double-click a blend to edit it)", layer.states.size(), layer.transitions.size());
        }
        m_ui.drawText(dl, { canvas.x + 10.0f * s, canvas.y + 8.0f * s }, statusText, statusCol);
        dl.rect(canvas, st.border);
        dl.popClip();

        // ---- Add State / Search Popup ----
        if (openAdd)
        {
            if (v.addAt.x == 0.0f && v.addAt.y == 0.0f)
                v.addAt = v.nav.toGraph(canvas, s, { canvas.x + canvas.w * 0.45f, canvas.y + canvas.h * 0.45f });
            v.search.clear();
            v.highlighted = 0;
            v.focusSearch = true;
            m_ui.openPopup("##agAdd");
        }
        if (m_ui.beginPopup("##agAdd", 290.0f * s))
        {
            if (v.focusSearch) { m_ui.focusText("##agSearch", ""); v.focusSearch = false; }
            const std::string* typing = m_ui.typing("##agSearch");
            const std::string now = typing ? *typing : v.search;
            const bool enter = typing && in.pressed(VK_RETURN);
            m_ui.inputText("##agSearch", v.search, true);
            if (now.empty()) m_ui.drawText(m_ui.draw(), { m_ui.lastItem().rect.x + 8.0f * s, m_ui.lastItem().rect.y + st.framePadding }, "Add or find state...", st.textDim);

            struct Item { std::string label, group; i32 kind; u32 existingId; };
            std::vector<Item> items = {
                { "New Clip State",     "Add", static_cast<i32>(AnimStateKind::Clip),     0 },
                { "New Blend 1D State", "Add", static_cast<i32>(AnimStateKind::Blend1D),  0 },
                { "New Blend 2D State", "Add", static_cast<i32>(AnimStateKind::Blend2D),  0 },
                { "New SubGraph State", "Add", static_cast<i32>(AnimStateKind::SubGraph), 0 },
                { "New Motion Matching State", "Add", static_cast<i32>(AnimStateKind::Match), 0 },
                { "New Empty State",    "Add", static_cast<i32>(AnimStateKind::Empty),    0 },
            };
            for (const auto& sd : layer.states)
                items.push_back({ "Go to: " + sd.name, "State", -1, sd.id });

            std::vector<const Item*> found;
            for (const auto& it : items) if (graphContainsNoCase(it.label, now)) found.push_back(&it);
            if (in.pressed(VK_DOWN)) ++v.highlighted;
            if (in.pressed(VK_UP))   --v.highlighted;
            v.highlighted = std::clamp(v.highlighted, 0, (std::max)(static_cast<i32>(found.size()) - 1, 0));

            const Item* chosen = nullptr;
            for (usize i = 0; i < found.size() && i < 16; ++i)
            {
                m_ui.pushId(static_cast<u64>(i) + 1);
                if (m_ui.menuItem(found[i]->label, found[i]->group, static_cast<i32>(i) == v.highlighted)) chosen = found[i];
                m_ui.popId();
            }
            if (in.pressed(VK_ESCAPE)) m_ui.closeCurrentPopup();
            if (enter && !found.empty()) { chosen = found[static_cast<usize>(v.highlighted)]; m_ui.closeCurrentPopup(); }
            if (chosen)
            {
                if (chosen->existingId != 0)
                {
                    v.selectedStates = { chosen->existingId };
                    v.selectedTransition = 0;
                    if (const AnimGraphStateDef* sd = v.doc.findState(v.activeLayer, chosen->existingId))
                        v.nav.pan = Vec2{ canvas.w, canvas.h } * (0.5f / (v.nav.zoom * s)) - sd->pos - Vec2{ 70.0f, 30.0f };
                }
                else
                {
                    std::vector<std::string> existing;
                    for (const auto& sd : layer.states) existing.push_back(sd.name);
                    AnimGraphStateDef stNew{};
                    stNew.id   = v.doc.nextId++;
                    stNew.kind = static_cast<AnimStateKind>(chosen->kind);
                    stNew.name = uniqueName(existing, stateKindName(stNew.kind));
                    stNew.pos  = v.addAt;
                    // Not on top of another one
                    for (usize k = 0; k < layer.states.size(); ++k)
                        for (const auto& other : layer.states)
                            if (std::abs(other.pos.x - stNew.pos.x) < 150.0f && std::abs(other.pos.y - stNew.pos.y) < 90.0f) stNew.pos.y = other.pos.y + 100.0f;
                    if (stNew.kind == AnimStateKind::Clip && !m_assets->animClips().empty())
                        stNew.clipPath = m_assets->pathOf(m_assets->animClips().front());
                    if (stNew.kind == AnimStateKind::Match && !m_assets->animClips().empty())
                        stNew.matchClips.push_back(m_assets->pathOf(m_assets->animClips().front()));
                    if (stNew.kind == AnimStateKind::Blend1D || stNew.kind == AnimStateKind::Blend2D)
                    {
                        stNew.paramX = v.doc.parameters.empty() ? "speed" : v.doc.parameters[0].name;
                        stNew.paramY = v.doc.parameters.size() > 1 ? v.doc.parameters[1].name : stNew.paramX;
                        const std::string c0 = m_assets->animClips().empty() ? "" : m_assets->pathOf(m_assets->animClips().front());
                        if (stNew.kind == AnimStateKind::Blend1D) stNew.samples1D.push_back({ 0.0f, c0 });
                        else stNew.samples2D.push_back({ { 0.0f, 0.0f }, c0 });
                    }
                    const u32 nid = stNew.id;
                    layer.states.push_back(std::move(stNew));
                    v.selectedStates = { nid };
                    v.selectedTransition = 0;
                    v.sideTab = 0;
                    v.nav.hasKeys = true;
                    animGraphEdited();
                }
            }
            m_ui.endPopup();
        }

        drawAnimGraphSide(side, livePlayer, liveMesh);
    }

    // ---- Blend Space 1D / 2D Interactive Plane Editor --------------------------------
    void EditorApp::drawAnimBlendSpaceCanvas(const Rect& canvas, AnimGraphStateDef& state, const AnimGraphPlayer* livePlayer)
    {
        const ui::Style& st = m_ui.style();
        const platform::InputState& in = m_ui.input();
        AnimGraphView& v = m_animGraph;
        const Vec2 mouse{ in.mouseX, in.mouseY };
        const f32 s = st.scale;
        ui::DrawList& dl = m_ui.draw();

        dl.pushClip(canvas);
        dl.rectFilled(canvas, rgba(20, 22, 27));
        const f32 padX = 48.0f * s;
        const f32 topM = 46.0f * s;
        const Rect plot{ canvas.x + padX, canvas.y + topM, (std::max)(60.0f, canvas.w - padX * 2.0f), (std::max)(60.0f, canvas.h - topM - 38.0f * s) };
        dl.rectFilled(plot, rgba(26, 28, 34));

        // Determine coordinate bounds from parameter definitions & existing samples
        f32 minX = -1.0f, maxX = 1.0f, minY = -1.0f, maxY = 1.0f;
        for (const auto& p : v.doc.parameters)
        {
            if (p.name == state.paramX) { minX = p.min; maxX = p.max; }
            if (p.name == state.paramY) { minY = p.min; maxY = p.max; }
        }
        if (state.kind == AnimStateKind::Blend1D)
            for (const auto& sm : state.samples1D) { minX = (std::min)(minX, sm.coord); maxX = (std::max)(maxX, sm.coord); }
        else
            for (const auto& sm : state.samples2D) { minX = (std::min)(minX, sm.coord.x); maxX = (std::max)(maxX, sm.coord.x); minY = (std::min)(minY, sm.coord.y); maxY = (std::max)(maxY, sm.coord.y); }
        if (maxX - minX < 0.1f) { minX -= 1.0f; maxX += 1.0f; }
        if (maxY - minY < 0.1f) { minY -= 1.0f; maxY += 1.0f; }

        auto toPlot = [&](Vec2 c) -> Vec2 {
            const f32 ux = (c.x - minX) / (maxX - minX);
            const f32 uy = state.kind == AnimStateKind::Blend1D ? 0.5f : (1.0f - (c.y - minY) / (maxY - minY));
            return { plot.x + ux * plot.w, plot.y + uy * plot.h };
        };
        auto fromPlot = [&](Vec2 p) -> Vec2 {
            const f32 ux = std::clamp((p.x - plot.x) / (std::max)(plot.w, 1.0f), 0.0f, 1.0f);
            const f32 uy = std::clamp(1.0f - (p.y - plot.y) / (std::max)(plot.h, 1.0f), 0.0f, 1.0f);
            return { minX + ux * (maxX - minX), minY + uy * (maxY - minY) };
        };

        // Grid lines + axes
        for (i32 g = 0; g <= 4; ++g)
        {
            const f32 u = static_cast<f32>(g) / 4.0f;
            const f32 gx = plot.x + plot.w * u;
            const f32 gy = plot.y + plot.h * u;
            dl.line({ gx, plot.y }, { gx, plot.bottom() }, rgba(42, 46, 55));
            m_ui.drawText(dl, { gx - 12.0f * s, plot.bottom() + 4.0f * s }, std::format("{:.1f}", minX + u * (maxX - minX)), st.textDim);
            if (state.kind == AnimStateKind::Blend2D)
            {
                dl.line({ plot.x, gy }, { plot.right(), gy }, rgba(42, 46, 55));
                m_ui.drawText(dl, { canvas.x + 6.0f * s, gy - 7.0f * s }, std::format("{:.1f}", maxY - u * (maxY - minY)), st.textDim);
            }
        }
        if (state.kind == AnimStateKind::Blend1D)
            dl.line({ plot.x, plot.y + plot.h * 0.5f }, { plot.right(), plot.y + plot.h * 0.5f }, rgba(95, 110, 140), 2.0f);

        // Live parameter marker
        if (livePlayer && livePlayer->graph)
        {
            const f32 lx = livePlayer->getParamByName(state.paramX, 0.0f);
            const f32 ly = state.kind == AnimStateKind::Blend2D ? livePlayer->getParamByName(state.paramY, 0.0f) : 0.0f;
            const Vec2 lp = toPlot({ std::clamp(lx, minX, maxX), std::clamp(ly, minY, maxY) });
            dl.line({ lp.x, plot.y }, { lp.x, plot.bottom() }, rgba(90, 235, 140, 120), 1.5f);
            if (state.kind == AnimStateKind::Blend2D) dl.line({ plot.x, lp.y }, { plot.right(), lp.y }, rgba(90, 235, 140, 120), 1.5f);
            dl.circleFilled(lp, 6.0f * s, rgba(100, 245, 150), 16);
            const std::string liveTxt = state.kind == AnimStateKind::Blend2D ? std::format("Live ({:.2f}, {:.2f})", lx, ly) : std::format("Live {:.2f}", lx);
            const f32 lw = m_ui.textWidth(liveTxt);
            const f32 lxPos = (lp.x + 10.0f * s + lw > canvas.right() - 6.0f) ? (lp.x - 10.0f * s - lw) : (lp.x + 10.0f * s);
            const f32 lyPos = (lp.y < plot.y + 18.0f * s) ? (lp.y + 10.0f * s) : (lp.y - 16.0f * s);
            m_ui.drawText(dl, { lxPos, lyPos }, liveTxt, rgba(120, 245, 160));
        }

        // Draw & drag sample points
        const bool overPlot = m_ui.isHovering(plot) && !m_ui.anyItemActive();
        const usize count = state.kind == AnimStateKind::Blend1D ? state.samples1D.size() : state.samples2D.size();
        i32 hoverSample = -1;
        for (usize i = 0; i < count; ++i)
        {
            const Vec2 sc = state.kind == AnimStateKind::Blend1D ? Vec2{ state.samples1D[i].coord, 0.0f } : state.samples2D[i].coord;
            const Vec2 pt = toPlot(sc);
            if ((pt - mouse).length() <= 11.0f * s) hoverSample = static_cast<i32>(i);
        }
        if (overPlot && in.mousePressed[0] && hoverSample >= 0)
        {
            v.selectedSample = hoverSample;
            v.draggingSample = true;
        }
        if (v.draggingSample)
        {
            if (in.mouseDown[0] && v.selectedSample >= 0 && static_cast<usize>(v.selectedSample) < count)
            {
                const Vec2 nc = fromPlot(mouse);
                if (state.kind == AnimStateKind::Blend1D) state.samples1D[static_cast<usize>(v.selectedSample)].coord = std::round(nc.x * 20.0f) * 0.05f;
                else state.samples2D[static_cast<usize>(v.selectedSample)].coord = { std::round(nc.x * 20.0f) * 0.05f, std::round(nc.y * 20.0f) * 0.05f };
            }
            if (!in.mouseDown[0]) { v.draggingSample = false; animGraphEdited(); }
        }

        for (usize i = 0; i < count; ++i)
        {
            const Vec2 sc = state.kind == AnimStateKind::Blend1D ? Vec2{ state.samples1D[i].coord, 0.0f } : state.samples2D[i].coord;
            const std::string& cp = state.kind == AnimStateKind::Blend1D ? state.samples1D[i].clipPath : state.samples2D[i].clipPath;
            const Vec2 pt = toPlot(sc);
            const bool sel = (static_cast<i32>(i) == v.selectedSample);
            const bool hov = (static_cast<i32>(i) == hoverSample);
            dl.circleFilled(pt, (sel || hov ? 8.0f : 6.0f) * s, sel ? rgba(255, 205, 85) : rgba(120, 190, 255), 16);
            const std::string tag = cp.empty() ? "(none)" : std::filesystem::path(cp).stem().string();
            const f32 tw = m_ui.textWidth(tag);
            const bool rightSide = (pt.x >= plot.x + plot.w * 0.5f && pt.x + 10.0f * s + tw > plot.right() - 4.0f);
            const f32 tx = rightSide
                ? (std::max)(plot.x + 4.0f * s, pt.x - 9.0f * s - tw)
                : (std::min)(canvas.right() - tw - 6.0f * s, pt.x + 9.0f * s);
            const f32 ty = (pt.y < plot.y + 16.0f * s) ? (pt.y - 18.0f * s)
                         : (pt.y > plot.bottom() - 20.0f * s) ? (pt.y - 19.0f * s)
                         : (rightSide ? (pt.y + 8.0f * s) : (pt.y - 18.0f * s));
            m_ui.drawText(dl, { tx, ty }, tag, sel ? rgba(255, 230, 140) : st.text);
        }

        const std::string hdr = state.kind == AnimStateKind::Blend2D
            ? std::format("Blend Space 2D: {}  (X: {}, Y: {}) — drag points to reposition", state.name, state.paramX, state.paramY)
            : std::format("Blend Space 1D: {}  (X: {}) — drag points to reposition", state.name, state.paramX);
        m_ui.drawText(dl, { canvas.x + 10.0f * s, canvas.y + 8.0f * s }, hdr, rgba(215, 190, 255));
        dl.rect(plot, rgba(72, 76, 92));
        dl.rect(canvas, st.border);
        dl.popClip();
    }

    // ---- Sidebar: Inspector, Layers, Parameters -------------------------------------
    void EditorApp::drawAnimGraphSide(const Rect& side, const AnimGraphPlayer* livePlayer, world::SkinnedMeshComponent* liveMesh)
    {
        AnimGraphView& v = m_animGraph;
        const ui::Style& st = m_ui.style();
        AnimGraphLayerDef& layer = v.doc.layers[v.activeLayer];

        m_ui.beginPanel("##agSide", side, true, st.panelBg);
        static const std::vector<std::string> sideTabs{ "Inspector", "Layers", "Params" };
        m_ui.tabBar("##agSideTabs", sideTabs, v.sideTab);

        if (!v.error.empty()) m_ui.textWrapped(v.error, rgba(245, 115, 95));

        auto clipPicker = [&](const std::string& label, std::string& clipPath) -> bool {
            reflect::AssetRef ref{ clipPath.empty() ? 0ull : content::AssetDatabase::idFromPath(clipPath) };
            if (drawAssetPicker(label, ref, reflect::AssetKind::AnimClip))
            {
                clipPath = ref.isValid() ? m_assets->pathOf(ref.id) : std::string{};
                return true;
            }
            return false;
        };

        // ---- Tab 0: Inspector (selected transition, selected state, or overview) ----
        if (v.sideTab == 0)
        {
            if (AnimGraphTransitionDef* tr = v.selectedTransition ? v.doc.findTransition(v.activeLayer, v.selectedTransition) : nullptr)
            {
                if (m_ui.button("Overview##agBackOv")) { v.selectedTransition = 0; v.selectedStates.clear(); }
                const std::string fromDisp = (tr->fromState.empty() || tr->fromState == "*") ? "Any State" : tr->fromState;
                m_ui.heading(std::format("{} -> {}", fromDisp, tr->toState));

                // Live diagnostics for why this transition did/did not fire
                if (livePlayer && livePlayer->graph)
                {
                    const CompiledAnimGraph& cg = *livePlayer->graph;
                    for (u32 ti = 0; ti < cg.transitions.size(); ++ti)
                    {
                        if (cg.transitions[ti].authorId != tr->id) continue;
                        const TransitionLiveDiag diag = inspectTransitionLive(cg, *livePlayer, static_cast<u32>(v.activeLayer), ti);
                        m_ui.textWrapped("Live: " + diag.reason, diag.active || diag.conditionMet ? rgba(120, 235, 145) : rgba(240, 180, 100));
                        break;
                    }
                }

                bool changed = false;
                changed |= m_ui.inputText("Condition##agCond", tr->condition);
                m_ui.tooltip("Comparisons of parameters, prop.<name>, fact.<name> joined by and / or / not (e.g. speed > 2.8 and grounded == true)");
                changed |= m_ui.dragFloat("Duration (s)##agDur", tr->duration, 0.01f, 0.0f, 5.0f);
                static const std::vector<std::string> curveNames{ "Linear", "SmoothStep", "EaseIn", "EaseOut", "Cubic", "Inertial" };
                i32 cIdx = static_cast<i32>(tr->curve);
                if (m_ui.combo("Curve##agCurve", cIdx, curveNames)) { tr->curve = static_cast<AnimTransitionCurve>(cIdx); changed = true; }
                changed |= m_ui.checkbox("Has Exit Time##agHasExit", tr->hasExitTime);
                if (tr->hasExitTime) changed |= m_ui.sliderFloat("Exit Time##agExit", tr->exitTime, 0.0f, 1.0f);
                changed |= m_ui.dragInt("Priority##agPri", tr->priority, 0.1f, -100, 100);
                changed |= m_ui.checkbox("Can Interrupt##agCanInt", tr->canInterrupt);
                static const std::vector<std::string> intNames{ "None", "Current", "Next", "Both" };
                i32 iIdx = static_cast<i32>(tr->interruptMode);
                if (m_ui.combo("Interrupt Mode##agIntMode", iIdx, intNames)) { tr->interruptMode = static_cast<AnimInterruptMode>(iIdx); changed = true; }
                changed |= m_ui.checkbox("Self Transition##agSelf", tr->canTransitionToSelf);
                if (changed) animGraphEdited();

                m_ui.spacing();
                if (m_ui.button("Delete Transition##agDelTr", { m_ui.availableWidth(), 0 }))
                {
                    const u32 delId = tr->id;
                    std::erase_if(layer.transitions, [&](const AnimGraphTransitionDef& o) { return o.id == delId; });
                    v.selectedTransition = 0;
                    animGraphEdited();
                }
            }
            else if (AnimGraphStateDef* sd = v.selectedStates.size() == 1 ? v.doc.findState(v.activeLayer, *v.selectedStates.begin()) : nullptr)
            {
                m_ui.heading("State: " + sd->name);
                bool changed = false;

                // Rename (updates entryState + all transitions referencing this state!)
                std::string renamed = sd->name;
                if (m_ui.inputText("Name##agStName", renamed) && !renamed.empty() && renamed != sd->name)
                {
                    const bool dup = std::any_of(layer.states.begin(), layer.states.end(), [&](const AnimGraphStateDef& o) { return o.name == renamed; });
                    if (!dup)
                    {
                        const std::string old = sd->name;
                        sd->name = renamed;
                        if (layer.entryState == old) layer.entryState = renamed;
                        for (auto& lt : layer.transitions)
                        {
                            if (lt.fromState == old) lt.fromState = renamed;
                            if (lt.toState == old) lt.toState = renamed;
                        }
                        changed = true;
                    }
                }

                if (layer.entryState != sd->name)
                {
                    if (m_ui.button("Set as Entry State##agEntry", { m_ui.availableWidth(), 0 }))
                    {
                        layer.entryState = sd->name;
                        for (auto& o : layer.states) o.isEntry = false;
                        changed = true;
                    }
                }
                else m_ui.textDim("Entry state of this layer");

                static const std::vector<std::string> kindNames{ "Empty", "Clip", "Blend1D", "Blend2D", "SubGraph", "Match" };
                i32 kIdx = static_cast<i32>(sd->kind);
                if (m_ui.combo("Kind##agKind", kIdx, kindNames)) { sd->kind = static_cast<AnimStateKind>(kIdx); changed = true; }

                if (sd->kind == AnimStateKind::Clip)
                {
                    changed |= clipPicker("Clip##agClip", sd->clipPath);
                }
                else if (sd->kind == AnimStateKind::Blend1D || sd->kind == AnimStateKind::Blend2D)
                {
                    std::vector<std::string> pNames;
                    for (const auto& p : v.doc.parameters) pNames.push_back(p.name);
                    if (!pNames.empty())
                    {
                        i32 px = static_cast<i32>(std::find(pNames.begin(), pNames.end(), sd->paramX) - pNames.begin());
                        if (px >= static_cast<i32>(pNames.size())) px = 0;
                        if (m_ui.combo("Param X##agPx", px, pNames)) { sd->paramX = pNames[static_cast<usize>(px)]; changed = true; }
                        if (sd->kind == AnimStateKind::Blend2D)
                        {
                            i32 py = static_cast<i32>(std::find(pNames.begin(), pNames.end(), sd->paramY) - pNames.begin());
                            if (py >= static_cast<i32>(pNames.size())) py = 0;
                            if (m_ui.combo("Param Y##agPy", py, pNames)) { sd->paramY = pNames[static_cast<usize>(py)]; changed = true; }
                        }
                    }
                    if (v.editingBlendState != sd->id && m_ui.button("Edit Blend Space##agOpenBs", { m_ui.availableWidth(), 0 }))
                    {
                        v.editingBlendState = sd->id;
                        v.selectedSample = -1;
                    }
                    m_ui.spacing();
                    m_ui.heading("Samples");
                    if (sd->kind == AnimStateKind::Blend1D)
                    {
                        usize removeIdx = sd->samples1D.size();
                        for (usize i = 0; i < sd->samples1D.size(); ++i)
                        {
                            m_ui.pushId(static_cast<u64>(i) + 100);
                            changed |= m_ui.dragFloat("Coord##s1c", sd->samples1D[i].coord, 0.05f, -100.0f, 100.0f);
                            changed |= clipPicker("Clip##s1cl", sd->samples1D[i].clipPath);
                            if (sd->samples1D.size() > 1 && m_ui.button("Remove##s1r")) removeIdx = i;
                            m_ui.separator();
                            m_ui.popId();
                        }
                        if (removeIdx < sd->samples1D.size()) { sd->samples1D.erase(sd->samples1D.begin() + static_cast<std::ptrdiff_t>(removeIdx)); changed = true; }
                        if (m_ui.button("+ Add Sample##s1a", { m_ui.availableWidth(), 0 }))
                        {
                            const std::string c0 = m_assets->animClips().empty() ? "" : m_assets->pathOf(m_assets->animClips().front());
                            sd->samples1D.push_back({ sd->samples1D.empty() ? 0.0f : sd->samples1D.back().coord + 1.0f, c0 });
                            changed = true;
                        }
                    }
                    else
                    {
                        usize removeIdx = sd->samples2D.size();
                        for (usize i = 0; i < sd->samples2D.size(); ++i)
                        {
                            m_ui.pushId(static_cast<u64>(i) + 200);
                            changed |= m_ui.dragFloat("X##s2x", sd->samples2D[i].coord.x, 0.05f, -100.0f, 100.0f);
                            changed |= m_ui.dragFloat("Y##s2y", sd->samples2D[i].coord.y, 0.05f, -100.0f, 100.0f);
                            changed |= clipPicker("Clip##s2cl", sd->samples2D[i].clipPath);
                            if (sd->samples2D.size() > 1 && m_ui.button("Remove##s2r")) removeIdx = i;
                            m_ui.separator();
                            m_ui.popId();
                        }
                        if (removeIdx < sd->samples2D.size()) { sd->samples2D.erase(sd->samples2D.begin() + static_cast<std::ptrdiff_t>(removeIdx)); changed = true; }
                        if (m_ui.button("+ Add Sample##s2a", { m_ui.availableWidth(), 0 }))
                        {
                            const std::string c0 = m_assets->animClips().empty() ? "" : m_assets->pathOf(m_assets->animClips().front());
                            sd->samples2D.push_back({ { 0.0f, 0.0f }, c0 });
                            changed = true;
                        }
                    }
                }
                else if (sd->kind == AnimStateKind::SubGraph)
                {
                    reflect::AssetRef ref{ sd->subGraphPath.empty() ? 0ull : content::AssetDatabase::idFromPath(sd->subGraphPath) };
                    if (drawAssetPicker("SubGraph##agSub", ref, reflect::AssetKind::AnimGraph))
                    {
                        sd->subGraphPath = ref.isValid() ? m_assets->pathOf(ref.id) : std::string{};
                        changed = true;
                    }
                }

                else if (sd->kind == AnimStateKind::Match)  // T26.11
                {
                    MatchSettings& m = sd->match;
                    changed |= m_ui.checkbox("Clips Move The Character##mmMoves", m.moves);
                    m_ui.tooltip("On: it goes exactly as in the clips, so that no foot slides; its Character Controller only says where it is wanted. Off: the controller moves it, quick and exact, and the clips follow.");
                    changed |= m_ui.checkbox("Hold Standing Feet##mmHold", m.hold);
                    m_ui.tooltip("A foot that stands in the clip stays where it is while blends, turns and other speeds move the body over it.");
                    changed |= m_ui.dragFloat("Follow The Path##mmPath", m.path, 0.05f, 0.0f, 20.0f);
                    m_ui.tooltip("How much it counts to go where it is wanted. More: it answers sooner.");
                    changed |= m_ui.dragFloat("Keep The Pose##mmBody", m.body, 0.05f, 0.0f, 20.0f);
                    m_ui.tooltip("How much it counts to go on from the pose it is in. More: it moves more smoothly.");
                    changed |= m_ui.dragFloat("Reach The Speed In (s)##mmReach", m.reach, 0.01f, 0.02f, 3.0f);
                    changed |= m_ui.dragFloat("Blend (s)##mmBlend", m.blend, 0.01f, 0.0f, 2.0f);
                    changed |= m_ui.dragFloat("Search Every (s)##mmEvery", m.every, 0.01f, 0.02f, 2.0f);
                    changed |= m_ui.dragFloat("Extra Turn (deg/s)##mmSteer", m.steer, 2.0f, 0.0f, 1440.0f);
                    m_ui.tooltip("How far it may be turned besides what the clips turn, to go exactly where it is wanted. Only while the clips move it.");
                    std::string feet;
                    for (const std::string& f : m.feet) feet += (feet.empty() ? "" : ", ") + f;
                    if (m_ui.inputText("Feet##mmFeet", feet))
                    {
                        m.feet.clear();
                        for (usize at = 0; at <= feet.size();)
                        {
                            const usize end = (std::min)(feet.find(',', at), feet.size());
                            std::string one = feet.substr(at, end - at);
                            one.erase(0, one.find_first_not_of(' ') == std::string::npos ? one.size() : one.find_first_not_of(' '));
                            while (!one.empty() && one.back() == ' ') one.pop_back();
                            if (!one.empty()) m.feet.push_back(std::move(one));
                            at = end + 1;
                        }
                        changed = true;
                    }
                    m_ui.tooltip("Names of the foot bones, with commas. Empty: they are found by the shape of the skeleton.");
                    m_ui.spacing();
                    m_ui.heading("Clips");
                    usize removeIdx = sd->matchClips.size();
                    for (usize i = 0; i < sd->matchClips.size(); ++i)
                    {
                        m_ui.pushId(static_cast<u64>(i) + 300);
                        changed |= clipPicker("Clip##mmc", sd->matchClips[i]);
                        if (sd->matchClips.size() > 1 && m_ui.button("Remove##mmr")) removeIdx = i;
                        m_ui.popId();
                    }
                    if (removeIdx < sd->matchClips.size()) { sd->matchClips.erase(sd->matchClips.begin() + static_cast<std::ptrdiff_t>(removeIdx)); changed = true; }
                    if (m_ui.button("+ Add Clip##mma", { m_ui.availableWidth(), 0 }) && !m_assets->animClips().empty())
                    {
                        sd->matchClips.push_back(m_assets->pathOf(m_assets->animClips().front()));
                        changed = true;
                    }
                    // All clips of the file the first one is from
                    const std::string from = sd->matchClips.empty() ? std::string{} : sd->matchClips.front().substr(0, sd->matchClips.front().find('#'));
                    if (from.size() < (sd->matchClips.empty() ? 0 : sd->matchClips.front().size()) && m_ui.button("+ All Clips Of That File##mmall", { m_ui.availableWidth(), 0 }))
                        for (const u64 id : m_assets->animClips())
                            if (const std::string p = m_assets->pathOf(id); p.starts_with(from + "#") && std::find(sd->matchClips.begin(), sd->matchClips.end(), p) == sd->matchClips.end())
                            {
                                sd->matchClips.push_back(p);
                                changed = true;
                            }
                }

                changed |= m_ui.dragFloat("Speed##agSpd", sd->speed, 0.02f, 0.0f, 5.0f);
                changed |= m_ui.checkbox("Looping##agLoop", sd->looping);
                changed |= m_ui.inputText("Sync Group##agSync", sd->syncGroup);
                m_ui.tooltip("States in the same sync group share foot phase across transitions");

                // Outgoing transitions from this state (clickable!)
                m_ui.spacing();
                m_ui.heading("Transitions From Here");
                for (const auto& lt : layer.transitions)
                {
                    if (lt.fromState != sd->name) continue;
                    const std::string lbl = std::format("{} -> {}  [{}]##trRow{}", lt.fromState, lt.toState,
                        lt.condition.empty() ? "exit" : lt.condition, lt.id);
                    if (m_ui.selectable(lbl, false))
                    {
                        v.selectedStates.clear();
                        v.selectedTransition = lt.id;
                    }
                }
                if (m_ui.button("+ Add Transition##agAddTr", { m_ui.availableWidth(), 0 }) && !layer.states.empty())
                {
                    std::string target = layer.states.front().name;
                    for (const auto& o : layer.states) if (o.name != sd->name) { target = o.name; break; }
                    AnimGraphTransitionDef nt{};
                    nt.id        = v.doc.nextId++;
                    nt.fromState = sd->name;
                    nt.toState   = target;
                    nt.condition = v.doc.parameters.empty() ? "true" : (v.doc.parameters[0].name + " > 0.5");
                    nt.duration  = 0.20f;
                    nt.curve     = AnimTransitionCurve::Inertial;
                    const u32 tid = nt.id;
                    layer.transitions.push_back(std::move(nt));
                    v.selectedStates.clear();
                    v.selectedTransition = tid;
                    changed = true;
                }

                // State events
                m_ui.spacing();
                m_ui.heading("Events");
                usize remEv = sd->events.size();
                for (usize ei = 0; ei < sd->events.size(); ++ei)
                {
                    m_ui.pushId(static_cast<u64>(ei) + 400);
                    changed |= m_ui.inputText("Event##agEvN", sd->events[ei].name);
                    changed |= m_ui.dragFloat("Time##agEvT", sd->events[ei].time, 0.01f, 0.0f, 10.0f);
                    changed |= m_ui.checkbox("Normalized##agEvNorm", sd->events[ei].normalized);
                    if (m_ui.button("Remove##agEvR")) remEv = ei;
                    m_ui.popId();
                }
                if (remEv < sd->events.size()) { sd->events.erase(sd->events.begin() + static_cast<std::ptrdiff_t>(remEv)); changed = true; }
                if (m_ui.button("+ Add Event##agEvA")) { sd->events.push_back({ 0.5f, "step", 1.0f, true }); changed = true; }

                if (changed) animGraphEdited();
            }
            else
            {
                m_ui.heading("Graph Overview");
                m_ui.textDim(std::format("Layer: {} ({} states, {} transitions)", layer.name, layer.states.size(), layer.transitions.size()));
                if (livePlayer && livePlayer->graph && v.activeLayer < livePlayer->layers.size())
                {
                    const CompiledAnimGraph& cg = *livePlayer->graph;
                    const AnimGraphLayerRuntime& lr = livePlayer->layers[v.activeLayer];
                    m_ui.spacing();
                    m_ui.heading("Live Transitions (Active State)");
                    const CompiledLayer& cl = cg.layers[v.activeLayer];
                    if (lr.currentState < cl.stateCount)
                    {
                        const CompiledState& cs = cg.states[cl.stateFirst + lr.currentState];
                        for (u32 i = 0; i < cs.transCount; ++i)
                        {
                            const u32 ti = cs.transFirst + i;
                            const CompiledTransition& ctr = cg.transitions[ti];
                            const TransitionLiveDiag d = inspectTransitionLive(cg, *livePlayer, static_cast<u32>(v.activeLayer), ti);
                            m_ui.textWrapped(std::format("-> {}: {}", cg.states[cl.stateFirst + ctr.toState].name, d.reason),
                                d.active || d.conditionMet ? rgba(120, 235, 145) : st.textDim);
                        }
                    }
                }
                m_ui.spacing();
                m_ui.heading("All Transitions");
                for (const auto& lt : layer.transitions)
                {
                    const std::string fromDisp = (lt.fromState.empty() || lt.fromState == "*") ? "*" : lt.fromState;
                    const std::string lbl = std::format("{} -> {}##ovTr{}", fromDisp, lt.toState, lt.id);
                    if (m_ui.selectable(lbl, false))
                    {
                        v.selectedStates.clear();
                        v.selectedTransition = lt.id;
                    }
                }
            }
        }
        // ---- Tab 1: Layers ----
        else if (v.sideTab == 1)
        {
            m_ui.heading("Layers");
            bool changed = false;
            for (usize li = 0; li < v.doc.layers.size(); ++li)
            {
                const bool sel = (li == v.activeLayer);
                if (m_ui.selectable(std::format("{} ({}){}##agL{}", v.doc.layers[li].name,
                    v.doc.layers[li].mask.empty() ? "FullBody" : v.doc.layers[li].mask,
                    v.doc.layers[li].additive ? ", Add" : "", li), sel))
                {
                    v.activeLayer        = li;
                    v.selectedStates.clear();
                    v.selectedTransition = 0;
                    v.editingBlendState  = 0;
                    v.nav.fit            = 2;
                }
            }
            m_ui.spacing();
            AnimGraphLayerDef& curL = v.doc.layers[v.activeLayer];
            changed |= m_ui.inputText("Layer Name##agLName", curL.name);
            changed |= m_ui.inputText("Bone Mask##agLMask", curL.mask);
            m_ui.tooltip("Named BoneMask (FullBody, UpperBody, RightArm, LeftArm, Head, LowerBody) or skeleton bone name (e.g. Spine1)");
            changed |= m_ui.sliderFloat("Weight##agLW", curL.weight, 0.0f, 1.0f);
            changed |= m_ui.checkbox("Additive##agLAdd", curL.additive);
            if (curL.additive)
            {
                changed |= m_ui.checkbox("Reference From Rest##agLRefR", curL.referenceFromRest);
                if (!curL.referenceFromRest) changed |= clipPicker("Reference Clip##agLRefC", curL.referenceClip);
            }
            m_ui.spacing();
            if (m_ui.button("+ Add Layer##agAddL", { m_ui.availableWidth(), 0 }))
            {
                std::vector<std::string> lNames;
                for (const auto& l : v.doc.layers) lNames.push_back(l.name);
                AnimGraphLayerDef nl{};
                nl.name       = uniqueName(lNames, "UpperBody");
                nl.mask       = "UpperBody";
                nl.weight     = 1.0f;
                nl.entryState = "Empty";
                AnimGraphStateDef es{};
                es.id   = v.doc.nextId++;
                es.name = "Empty";
                es.kind = AnimStateKind::Empty;
                es.pos  = { 100.0f, 120.0f };
                nl.states.push_back(std::move(es));
                v.doc.layers.push_back(std::move(nl));
                v.activeLayer = v.doc.layers.size() - 1;
                changed = true;
            }
            if (v.doc.layers.size() > 1 && m_ui.button("Remove Layer##agRemL", { m_ui.availableWidth(), 0 }))
            {
                v.doc.layers.erase(v.doc.layers.begin() + static_cast<std::ptrdiff_t>(v.activeLayer));
                if (v.activeLayer >= v.doc.layers.size()) v.activeLayer = v.doc.layers.size() - 1;
                changed = true;
            }
            if (changed) animGraphEdited();
        }
        // ---- Tab 2: Parameters (with live preview sliders!) ----
        else
        {
            m_ui.heading("Parameters");
            if (liveMesh) m_ui.textDim("Sliders drive the watched character live:");
            bool changed = false;
            usize removeIdx = v.doc.parameters.size();
            AnimGraphPlayer* mutPlayer = liveMesh ? mutableEntityAnimGraph(*liveMesh) : nullptr;
            for (usize pi = 0; pi < v.doc.parameters.size(); ++pi)
            {
                auto& p = v.doc.parameters[pi];
                m_ui.pushId(static_cast<u64>(pi) + 600);

                // Live interactive preview widget
                f32 liveVal = mutPlayer ? mutPlayer->getParamByName(p.name, p.defaultValue) : p.defaultValue;
                if (p.type == AnimGraphParamType::Bool)
                {
                    bool b = liveVal != 0.0f;
                    if (m_ui.checkbox(p.name + "##lp", b))
                    {
                        if (mutPlayer) (void)mutPlayer->setParamByName(p.name, b ? 1.0f : 0.0f);
                        else { p.defaultValue = b ? 1.0f : 0.0f; changed = true; }
                    }
                }
                else if (p.type == AnimGraphParamType::Trigger)
                {
                    if (m_ui.button("Fire " + p.name + "##lp", { m_ui.availableWidth(), 0 }))
                    {
                        if (mutPlayer) (void)mutPlayer->setParamByName(p.name, 1.0f);
                    }
                }
                else if (p.type == AnimGraphParamType::Int)
                {
                    i32 iv = static_cast<i32>(std::lround(liveVal));
                    if (m_ui.dragInt(p.name + "##lp", iv, 0.1f, static_cast<i32>(p.min), static_cast<i32>(p.max)))
                    {
                        if (mutPlayer) (void)mutPlayer->setParamByName(p.name, static_cast<f32>(iv));
                        else { p.defaultValue = static_cast<f32>(iv); changed = true; }
                    }
                }
                else
                {
                    if (m_ui.sliderFloat(p.name + "##lp", liveVal, p.min, p.max))
                    {
                        if (mutPlayer) (void)mutPlayer->setParamByName(p.name, liveVal);
                        else { p.defaultValue = liveVal; changed = true; }
                    }
                }

                // Authoring details (collapsible per parameter to keep the list clean)
                if (m_ui.collapsingHeader("Edit##pe", false))
                {
                    std::string rn = p.name;
                    if (m_ui.inputText("Name##pn", rn) && !rn.empty() && rn != p.name)
                    {
                        const std::string old = p.name;
                        p.name = rn;
                        for (auto& l : v.doc.layers)
                            for (auto& sDef : l.states)
                            {
                                if (sDef.paramX == old) sDef.paramX = rn;
                                if (sDef.paramY == old) sDef.paramY = rn;
                            }
                        changed = true;
                    }
                    static const std::vector<std::string> pTypes{ "Float", "Bool", "Int", "Trigger" };
                    i32 ti = static_cast<i32>(p.type);
                    if (m_ui.combo("Type##pt", ti, pTypes)) { p.type = static_cast<AnimGraphParamType>(ti); changed = true; }
                    changed |= m_ui.dragFloat("Default##pd", p.defaultValue, 0.05f, -1000.0f, 1000.0f);
                    if (p.type == AnimGraphParamType::Float || p.type == AnimGraphParamType::Int)
                    {
                        changed |= m_ui.dragFloat("Min##pmin", p.min, 0.1f, -1000.0f, 1000.0f);
                        changed |= m_ui.dragFloat("Max##pmax", p.max, 0.1f, -1000.0f, 1000.0f);
                    }
                    if (m_ui.button("Remove##pr")) removeIdx = pi;
                }
                m_ui.popId();
            }
            if (removeIdx < v.doc.parameters.size())
            {
                v.doc.parameters.erase(v.doc.parameters.begin() + static_cast<std::ptrdiff_t>(removeIdx));
                changed = true;
            }
            m_ui.spacing();
            m_ui.separator();
            m_ui.inputText("New Name##npn", v.newParamName);
            static const std::vector<std::string> pTypes{ "Float", "Bool", "Int", "Trigger" };
            m_ui.combo("New Type##npt", v.newParamType, pTypes);
            if (m_ui.button("+ Add Parameter##agAddP", { m_ui.availableWidth(), 0 }))
            {
                std::vector<std::string> existing;
                for (const auto& p : v.doc.parameters) existing.push_back(p.name);
                const auto pt = static_cast<AnimGraphParamType>(v.newParamType);
                v.doc.parameters.push_back({ uniqueName(existing, v.newParamName.empty() ? "param" : v.newParamName),
                    pt, 0.0f, 0.0f, (pt == AnimGraphParamType::Bool || pt == AnimGraphParamType::Trigger) ? 1.0f : 10.0f });
                changed = true;
            }
            if (changed) animGraphEdited();
        }
        m_ui.endPanel();
    }
}
