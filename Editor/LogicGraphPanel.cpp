// Acheron Studio - the Logic Graph tab (T21.4): nodes for what an entity class does. Edits take effect at once, also while the
// game runs; values on the wires, breakpoints and single steps show what it does.
#include "EditorApp.h"
#include "GraphCanvas.h"
#include <Acheron/Core/JsonWriter.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Script/ScriptRuntime.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <unordered_map>

namespace acheron::editor
{
    using namespace script;
    using ui::Rect;
    using ui::rgba;

    namespace
    {
        constexpr usize kMaxUndo = 200;

        u32 colorOf(PinType t)
        {
            switch (t)
            {
                case PinType::Flow:   return rgba(232, 232, 238);
                case PinType::Number: return rgba(110, 205, 240);
                case PinType::Bool:   return rgba(225, 95, 95);
                case PinType::Vec3:   return rgba(240, 200, 80);
                case PinType::Text:   return rgba(225, 130, 205);
                case PinType::Entity: return rgba(110, 215, 130);
                case PinType::List:   return rgba(170, 140, 240);
                default:              return rgba(165, 172, 185);
            }
        }

        u32 headerOf(std::string_view kind)
        {
            if (kind == "comment") return rgba(84, 80, 52);
            std::string_view group;
            for (const GraphKind& k : graphKinds()) if (k.kind == kind) group = k.group;
            if (group == "Events") return rgba(134, 50, 46);
            if (group == "Flow") return rgba(78, 80, 92);
            if (group == "Time") return rgba(46, 96, 112);
            if (group == "Messages") return rgba(120, 82, 30);
            if (group == "Math") return rgba(52, 98, 62);
            if (group == "Functions") return rgba(46, 74, 130);
            return rgba(92, 62, 120);
        }

        u32 faded(u32 color, f32 alpha) { return graphFaded(color, alpha); }

        void wire(ui::DrawList& dl, Vec2 a, Vec2 b, u32 color, f32 width) { drawGraphBezierWire(dl, a, b, color, width); }

        bool contains(std::string_view hay, std::string_view needle) { return graphContainsNoCase(hay, needle); }

        std::string shown(const JsonValue& v)
        {
            if (v.isBool()) return v.asBool() ? "true" : "false";
            if (v.isNumber()) return std::format("{:.6g}", v.asNumber());
            if (v.isString()) return "\"" + v.asString() + "\"";
            if (v.isArray())
            {
                std::string out = "(";
                for (usize i = 0; i < v.size(); ++i) out += (i ? ", " : "") + shown(v[i]);
                return out + ")";
            }
            return "";
        }

        std::string shortened(std::string s, usize most) { return graphShortened(std::move(s), most); }

        std::string joined(const std::vector<std::string>& v)
        {
            std::string out;
            for (const std::string& s : v) out += (out.empty() ? "" : ", ") + s;
            return out;
        }

        std::vector<std::string> split(const std::string& s)
        {
            std::vector<std::string> out;
            std::string word;
            for (const char c : s + ",")
            {
                if (c != ',') { if (c != ' ') word.push_back(c); continue; }
                if (!word.empty()) out.push_back(word);
                word.clear();
            }
            return out;
        }

        const GraphPin* pinOf(const std::vector<GraphPin>& pins, std::string_view name)
        {
            for (const GraphPin& p : pins) if (p.name == name) return &p;
            return nullptr;
        }

        bool writeFile(const std::string& path, const std::string& text) { return graphWriteFileAtomic(path, text); }
    }

    // ---- the open graph ---------------------------------------------------------------------------------------------
    void EditorApp::openGraph(const std::string& path)
    {
        LogicGraphView& v = m_logicGraph;
        m_bottomTab = kGraphTab;
        m_bottomHeight = (std::max)(m_bottomHeight, 420.0f * m_ui.style().scale);
        if (v.path == path) return;
        if (!v.path.empty() && v.text != v.onDisk) m_unsavedGraphs[v.path] = v.text;
        const content::ScriptAsset* s = m_assets->script(m_assets->resolve(path, reflect::AssetKind::Script));
        LogicGraphView next;
        next.large = v.large;
        next.copiedNodes = std::move(v.copiedNodes);
        next.copiedLinks = std::move(v.copiedLinks);
        v = std::move(next);
        if (!s || !isGraphSource(s->source)) { notify(std::format("{} is not a logic graph", path)); return; }
        v.path = path;
        v.inUse = v.text = v.onDisk = s->source;
        if (const auto kept = m_unsavedGraphs.find(path); kept != m_unsavedGraphs.end())  // was left without saving
        {
            v.text = kept->second;
            std::ifstream f(m_assets->contentRoot() + path, std::ios::binary);
            v.onDisk.assign(std::istreambuf_iterator<char>(f), {});
            m_unsavedGraphs.erase(kept);
        }
        // Written by hand or by another program it may look different and be the same.
        if (std::string ignored; readGraph(v.onDisk, v.graph, ignored)) v.onDisk = writeGraph(v.graph);
        if (!readGraph(v.text, v.graph, v.error)) return;
        v.text = writeGraph(v.graph);
        applyGraph();
    }

    // Gives the open graph to the game, unless it has mistakes: then the last good one stays in use.
    void EditorApp::applyGraph()
    {
        LogicGraphView& v = m_logicGraph;
        v.error.clear();
        v.errorNode = 0;
        content::ScriptAsset* s = m_assets->script(m_assets->resolve(v.path, reflect::AssetKind::Script));
        if (!s) return;
        if (JsonValue::Array properties; scriptProperties(v.text, properties, v.error) && v.text != s->source)
        {
            s->source = v.text;
            m_assets->classLibrary().forgetLogic(v.path);
            (void)m_assets->classLibrary().refresh(m_scene);
        }
        if (v.error.empty())
        {
            v.inUse = v.text;
            for (const u64 id : m_assets->entityClasses())
            {
                const auto cls = m_assets->classLibrary().find(id);
                if (!cls || std::find(cls->logic.begin(), cls->logic.end(), v.path) == cls->logic.end()) continue;
                if (!compileClass(*m_assets, *cls, v.error)) break;
            }
        }
        if (const usize at = v.error.find("Node "); at != std::string::npos)
        {
            v.errorNode = static_cast<u32>(std::atoi(v.error.c_str() + at + 5));
            v.error.erase(0, at);
            const usize colon = v.error.find(": ");
            if (const GraphNode* n = v.graph.node(v.errorNode); n && colon != std::string::npos) v.error = graphTitle(*n) + v.error.substr(colon);
        }
    }

    // After v.graph was changed: one step of undo.
    void EditorApp::graphEdited(bool newStep)
    {
        LogicGraphView& v = m_logicGraph;
        v.graph.dropLooseLinks();
        std::string text = writeGraph(v.graph);
        if (text == v.text) return;
        if (newStep || v.undo.empty())
        {
            v.undo.push_back(std::move(v.text));
            if (v.undo.size() > kMaxUndo) v.undo.pop_front();
        }
        v.redo.clear();
        v.text = std::move(text);
        applyGraph();
    }

    void EditorApp::graphUndo(bool back)
    {
        LogicGraphView& v = m_logicGraph;
        auto& from = back ? v.undo : v.redo;
        if (from.empty()) return;
        (back ? v.redo : v.undo).push_back(std::move(v.text));
        v.text = std::move(from.back());
        from.pop_back();
        std::string error;
        (void)readGraph(v.text, v.graph, error);
        std::erase_if(v.selected, [&](u32 id) { return !v.graph.node(id); });
        applyGraph();
    }

    void EditorApp::saveGraph()
    {
        LogicGraphView& v = m_logicGraph;
        if (v.path.empty()) return;
        if (!writeFile(m_assets->contentRoot() + v.path, v.text)) { notify(std::format("Cannot write {}", v.path)); return; }
        v.onDisk = v.text;
        if (content::ScriptAsset* s = m_assets->script(m_assets->resolve(v.path, reflect::AssetKind::Script)); s && !s->filePath.empty())
        {
            std::error_code ec;
            s->lastWrite   = std::filesystem::last_write_time(s->filePath, ec);  // its own change, nothing to reload
            s->hasFileTime = !ec;
        }
        notify(std::format("Saved {}", v.path));
    }

    // ---- what a node can be made from ----
    void EditorApp::graphChoices()
    {
        LogicGraphView& v = m_logicGraph;
        v.choices.clear();
        const auto add = [&](std::string label, std::string_view group, std::string help, std::string kind, std::string name = {}, std::vector<std::string> params = {}) {
            v.choices.push_back({ std::move(label), std::string(group), std::move(help), { 0, std::move(kind), std::move(name), {}, std::move(params), {}, false } }); };

        for (const GraphKind& k : graphKinds())
        {
            const std::string kind(k.kind), title(k.title), help(k.help);
            if (kind == "op")
                for (const char* op : { "+", "-", "*", "/", "%", "==", "!=", "<", "<=", ">", ">=", "and", "or" }) add(std::format("a {} b", op), k.group, help, kind, op);
            else if (kind == "message") add("On Message...", k.group, help, kind, "message", { "from" });
            else if (kind == "function") add("Function...", k.group, help, kind, "newFunction");
            else if (kind == "send") add("Send Message...", k.group, help, kind, "message", { "from" });
            else if (kind == "sequence" || kind == "list" || kind == "choice") add(title, k.group, help, kind, "2");
            else if (kind == "member") for (const char* m : { "x", "y", "z", "count" }) add(std::format("Get .{}", m), k.group, help, kind, m);
            else if (kind == "expression") add(title, k.group, help, kind, "a + b");
            else if (kind == "comment") add(title, k.group, help, kind, "Note");
            else if (kind != "get" && kind != "set" && kind != "field" && kind != "setField" && kind != "call" && kind != "callOn" && kind != "setMember") add(title, k.group, help, kind);
        }
        add("Get...", "Values", "A variable, a property, a part of the class", "get", "self");
        add("Set In...", "Values", "Changes a property or variable of another entity", "setMember", "open");
        add("Call On...", "Functions", "A function in the logic of another entity", "callOn", "name");

        // What this graph and its class have.
        for (const auto& [name, value] : v.graph.variables)
        {
            add("Get " + name, "Variables", "A variable of this graph", "get", name);
            add("Set " + name, "Variables", "A variable of this graph", "set", name);
        }
        std::set<std::string> properties, parts;
        for (const JsonValue& p : v.graph.properties) properties.insert(p["name"].asString());
        const std::function<void(const entity::ClassNode&, const std::string&)> walk = [&](const entity::ClassNode& n, const std::string& path) {
            for (const entity::ClassNode& c : n.children) { const std::string p = path.empty() ? c.id : path + "/" + c.id; parts.insert(p); walk(c, p); } };
        for (const u64 id : m_assets->entityClasses())
        {
            const auto cls = m_assets->classLibrary().find(id);
            if (!cls || std::find(cls->logic.begin(), cls->logic.end(), v.path) == cls->logic.end()) continue;
            if (cls->properties) for (const reflect::FieldInfo& f : cls->properties->fields) properties.insert(f.name);
            walk(cls->root, "");
        }
        for (const std::string& p : properties) { add("Get " + p, "Properties", "A property of the class", "get", p); add("Set " + p, "Properties", "A property of the class", "set", p); }
        for (const std::string& p : parts) add("Part " + p, "Parts", "An entity inside of this one", "get", p);
        add("self", "Parts", "This entity", "get", "self");

        // Messages other graphs and scripts listen to are found by their names in the classes that use them.
        std::map<std::string, std::vector<std::string>> messages;
        for (const u64 id : m_assets->scripts())
        {
            const content::ScriptAsset* s = m_assets->script(id);
            LogicGraph other;
            std::string error;
            if (!s || !isGraphSource(s->source) || !readGraph(s->source, other, error)) continue;
            for (const GraphNode& n : other.nodes) if (n.kind == "message") messages[n.name] = n.params;
        }
        messages.try_emplace("interact", std::vector<std::string>{ "from" });
        for (const auto& [name, params] : messages)
        {
            add("On " + name, "Messages", "When this message arrives", "message", name, params);
            add("Send " + name, "Messages", "To an entity; without one, to everybody who listens", "send", name, params);
        }
        for (const GraphNode& n : v.graph.nodes) if (n.kind == "function") add(n.name, "Functions of this graph", "", "call", n.name, n.params);
        for (const ScriptFunction& f : scriptFunctions()) add(std::string(f.name), "Functions", std::string(f.help), "call", std::string(f.name), f.name == "log" ? std::vector<std::string>{ "1" } : std::vector<std::string>{});
        for (const reflect::TypeInfo* t : reflect::TypeRegistry::instance().components())
            for (const reflect::FieldInfo& f : t->fields)
            {
                add(std::format("Get {}.{}", t->name, f.name), "Components", f.tooltip, "field", t->name + "." + f.name);
                add(std::format("Set {}.{}", t->name, f.name), "Components", f.tooltip, "setField", t->name + "." + f.name);
            }
    }

    // ---- the panel --------------------------------------------------------------------------------------------------
    void EditorApp::drawLogicGraphPanel(const Rect&)
    {
        const ui::Style& st = m_ui.style();
        const platform::InputState& in = m_ui.input();
        LogicGraphView& v = m_logicGraph;
        ScriptDebugger& debug = scriptDebugger();
        const Vec2 mouse{ in.mouseX, in.mouseY };
        const f32 s = st.scale;

        // Changed by another program, and not here: take it.
        const content::ScriptAsset* asset = v.path.empty() ? nullptr : m_assets->script(m_assets->resolve(v.path, reflect::AssetKind::Script));
        if (asset && asset->source != v.inUse && asset->source != v.text && v.text == v.onDisk)
        {
            v.undo.push_back(v.text);
            v.inUse = asset->source;
            (void)readGraph(v.inUse, v.graph, v.error);
            v.text = v.onDisk = writeGraph(v.graph);
            std::erase_if(v.selected, [&](u32 id) { return !v.graph.node(id); });
        }

        // ---- toolbar ----
        std::vector<std::string> paths, names;
        for (const u64 id : m_assets->scripts())
            if (const content::ScriptAsset* g = m_assets->script(id); g && g->path.ends_with(kGraphExtension))
            {
                paths.push_back(g->path);
                names.push_back(g->path.substr(g->path.rfind('/') + 1) + (g->path == v.path ? (v.text != v.onDisk ? " *" : "") : (m_unsavedGraphs.contains(g->path) ? " *" : "")));
            }
        i32 current = static_cast<i32>(std::find(paths.begin(), paths.end(), v.path) - paths.begin());
        if (v.path.empty()) { paths.insert(paths.begin(), ""); names.insert(names.begin(), "Open a graph..."); current = 0; }
        {
            const Rect cr = m_ui.allocate(210.0f * s, m_ui.frameHeight());
            m_ui.beginPanel("##lgCombo", { cr.x - st.padding, cr.y - st.padding, cr.w + st.padding * 2, cr.h + st.padding * 2 }, false, 0);
            const bool changed = m_ui.combo("##logicGraphs", current, names);
            m_ui.endPanel();
            if (changed && current >= 0 && !paths[static_cast<usize>(current)].empty()) { openGraph(paths[static_cast<usize>(current)]); return; }
        }
        if (v.path.empty())
        {
            m_ui.textWrapped("A logic graph says what an entity class does. Open a class and press New Graph next to its Logic, or choose a graph above.", st.textDim);
            return;
        }
        m_ui.sameLine(6);
        if (m_ui.button("Save##graph")) saveGraph();
        m_ui.tooltip("Ctrl+S in the graph");
        m_ui.sameLine(4);
        const bool addPressed = m_ui.button("Add Node##graph");
        m_ui.tooltip("Or right-click in the graph, or let go of a wire over an empty place");
        m_ui.sameLine(4);
        if (m_ui.button("Show All##graph")) v.fit = 2;
        m_ui.tooltip("F");
        m_ui.sameLine(4);
        if (m_ui.button(v.large ? "Smaller##graph" : "Larger##graph")) { v.large = !v.large; v.fit = 2; }
        m_ui.tooltip("The graph takes the window; the game stays next to it");
        const bool stopped = !debug.stops.empty() && m_playing;
        if (stopped)
        {
            const ScriptDebugger::Stop stop = debug.stops[0];
            m_ui.sameLine(14);
            if (m_ui.button("Continue##graph") || (v.hasKeys && in.pressed(VK_F5))) { debug.stops.clear(); m_paused = false; }
            m_ui.tooltip("F5");
            m_ui.sameLine(4);
            if (m_ui.button("Step##graph") || (v.hasKeys && in.pressed(VK_F10)))
            {
                debug.stops.clear();
                debug.step = true;
                debug.stepIn = stop.entity;
                m_paused = false;
            }
            m_ui.tooltip("F10: goes on to the next node of this entity");
        }

        // ---- layout ----
        const Rect body = m_ui.contentRegion();
        const f32 sideW = (std::min)(270.0f * s, body.w * 0.4f);
        const Rect canvas{ body.x, body.y, body.w - sideW - 6.0f, (std::max)(body.h, 40.0f) };
        const Rect side{ canvas.right() + 6.0f, body.y, sideW, canvas.h };
        m_ui.mark("canvas", canvas);

        // Which entity is watched: the stopped one, the selected one, the first that runs this graph.
        v.tracing = false;
        if (m_playing && debug.graphs)
        {
            ecs::EntityId e = stopped && debug.stops[0].path == v.path ? debug.stops[0].entity : m_selected;
            while (m_scene.isValid(e) && !v.tracing) { v.tracing = graphTrace(m_entities, e, v.path, v.trace); v.watched = e; if (!v.tracing) e = m_scene.parentOf(e); }
            if (!v.tracing && m_scene.isValid(v.watched)) v.tracing = graphTrace(m_entities, v.watched, v.path, v.trace);
            if (!v.tracing)
                m_scene.registry().each<entity::ClassInstanceComponent>([&](ecs::EntityId x, const entity::ClassInstanceComponent& c) {
                    if (v.tracing || !c.resolved || std::find(c.resolved->logic.begin(), c.resolved->logic.end(), v.path) == c.resolved->logic.end()) return;
                    v.tracing = graphTrace(m_entities, x, v.path, v.trace);
                    v.watched = x; });
        }

        // ---- where everything is ----
        const f32 lineH = m_font.lineHeight(), row = lineH * 1.35f, head = lineH * 1.6f, foot = lineH * 0.4f;  // at zoom 1
        struct Box { std::vector<GraphPin> in, out; Vec2 size; std::string title; };
        std::unordered_map<u32, Box> boxes;
        const auto isWired = [&](u32 id, const std::string& pin) { return std::any_of(v.graph.links.begin(), v.graph.links.end(), [&](const GraphLink& l) { return l.to == id && l.in == pin; }); };
        const auto labelOf = [&](const GraphNode& n, const GraphPin& p, bool input) -> std::string {
            if (p.type == PinType::Flow) return p.name == "do" || p.name == "then" ? std::string() : p.name;
            if (!input) return p.name == "value" || p.name == "result" ? std::string() : p.name;
            if (isWired(n.id, p.name)) return p.name;
            const auto own = n.values.find(p.name);
            const std::string value = shown(own != n.values.end() && !own->second.isNull() ? own->second : p.value);
            return value.empty() ? p.name + (p.optional ? "" : " ?") : std::format("{}: {}", p.name, shortened(value, 22)); };
        for (const GraphNode& n : v.graph.nodes)
        {
            Box& b = boxes[n.id];
            graphPins(n, b.in, b.out);
            b.title = shortened(graphTitle(n), n.kind == "comment" ? 90 : 44);
            f32 wide = 0.0f, wideOut = 0.0f;
            for (const GraphPin& p : b.in) wide = (std::max)(wide, m_ui.textWidth(labelOf(n, p, true)));
            for (const GraphPin& p : b.out) wideOut = (std::max)(wideOut, m_ui.textWidth(labelOf(n, p, false)));
            b.size = { (std::max)({ 76.0f * s, m_ui.textWidth(b.title) + 20.0f * s, wide + wideOut + 38.0f * s }), head + row * static_cast<f32>((std::max)(b.in.size(), b.out.size())) + (n.kind == "comment" ? 0.0f : foot) };
        }
        if (v.fit && !v.graph.nodes.empty() && canvas.h > 60.0f)
        {
            Vec2 lo{ 1e9f, 1e9f }, hi{ -1e9f, -1e9f };
            for (const GraphNode& n : v.graph.nodes)
            {
                if (!v.selected.empty() && !v.selected.contains(n.id)) continue;
                const Vec2 size = boxes[n.id].size * (1.0f / s);
                lo = { (std::min)(lo.x, n.pos.x), (std::min)(lo.y, n.pos.y) };
                hi = { (std::max)(hi.x, n.pos.x + size.x), (std::max)(hi.y, n.pos.y + size.y) };
            }
            const f32 pad = 24.0f;
            v.zoom = std::clamp((std::min)(canvas.w / s / (hi.x - lo.x + pad * 2), canvas.h / s / (hi.y - lo.y + pad * 2)), 0.05f, 1.0f);
            v.pan  = { canvas.w / s / v.zoom * 0.5f - (lo.x + hi.x) * 0.5f, canvas.h / s / v.zoom * 0.5f - (lo.y + hi.y) * 0.5f };
            --v.fit;
        }

        if (stopped && debug.stops[0].path == v.path && v.shownStop != debug.stops[0].node)  // bring the node into view
            if (const GraphNode* n = v.graph.node(debug.stops[0].node))
            {
                v.zoom = (std::max)(v.zoom, 0.62f);
                v.pan  = Vec2{ canvas.w, canvas.h } * (0.5f / (v.zoom * s)) - n->pos - boxes[n->id].size * (0.5f / s);
            }
        v.shownStop = stopped ? debug.stops[0].node : 0;

        // ---- moving about ----
        const bool over = m_ui.isHovering(canvas) && !m_ui.anyItemActive();
        if (in.mousePressed[0] || in.mousePressed[1]) v.hasKeys = over;
        const f32 z = v.zoom * s;
        const auto toGraph  = [&](Vec2 p) { return Vec2{ (p.x - canvas.x) / z - v.pan.x, (p.y - canvas.y) / z - v.pan.y }; };
        const auto toScreen = [&](Vec2 p) { return Vec2{ canvas.x + (p.x + v.pan.x) * z, canvas.y + (p.y + v.pan.y) * z }; };
        const auto boxRect  = [&](const GraphNode& n) { const Vec2 p = toScreen(n.pos), size = boxes[n.id].size * v.zoom; return Rect{ p.x, p.y, size.x, size.y }; };
        const auto pinAt = [&](const GraphNode& n, usize i, bool output) { const Rect b = boxRect(n); return Vec2{ output ? b.right() : b.x, b.y + (head + row * (static_cast<f32>(i) + 0.5f)) * v.zoom }; };
        const auto placeOf = [&](u32 id, const std::string& pin, bool output) -> std::optional<Vec2> {
            const GraphNode* n = v.graph.node(id);
            if (!n) return std::nullopt;
            const std::vector<GraphPin>& pins = output ? boxes[id].out : boxes[id].in;
            for (usize i = 0; i < pins.size(); ++i) if (pins[i].name == pin) return pinAt(*n, i, output);
            return std::nullopt; };

        if (over && in.wheel != 0.0f)
        {
            const Vec2 fixed = toGraph(mouse);
            v.zoom = std::clamp(v.zoom * std::pow(1.15f, in.wheel), 0.05f, 2.0f);
            v.pan  = { (mouse.x - canvas.x) / (v.zoom * s) - fixed.x, (mouse.y - canvas.y) / (v.zoom * s) - fixed.y };
        }

        // What is below the mouse.
        u32 hoverNode = 0;
        const GraphPin* hoverPin = nullptr;
        bool hoverOut = false;
        if (over || v.drag == LogicGraphView::Drag::Wire)
        {
            f32 nearest = (std::max)(9.0f * z, 7.0f);
            const auto offer = [&](const GraphNode& n, const GraphPin& p, usize i, bool output) {
                const f32 d = (pinAt(n, i, output) - mouse).length();
                if (d < nearest) { nearest = d; hoverNode = n.id; hoverPin = &p; hoverOut = output; } };
            for (const GraphNode& n : v.graph.nodes) if (boxRect(n).contains(mouse.x, mouse.y)) hoverNode = n.id;  // the last is on top
            for (const GraphNode& n : v.graph.nodes)
            {
                const Box& b = boxes[n.id];
                for (usize i = 0; i < b.in.size(); ++i) offer(n, b.in[i], i, false);
                for (usize i = 0; i < b.out.size(); ++i) offer(n, b.out[i], i, true);
            }
        }

        using Drag = LogicGraphView::Drag;
        bool openAdd = false;
        if (over && in.mousePressed[0])
        {
            v.dragStart = mouse;
            v.moved = {};
            if (hoverPin)
            {
                v.drag = Drag::Wire;
                v.wireNode = hoverNode;
                v.wirePin  = hoverPin->name;
                v.wireOut  = hoverOut;
                // Pulling at the end of a wire takes it off.
                const auto l = std::find_if(v.graph.links.begin(), v.graph.links.end(), [&](const GraphLink& x) { return !hoverOut && hoverPin->type != PinType::Flow && x.to == hoverNode && x.in == hoverPin->name; });
                if (l != v.graph.links.end()) { v.wireNode = l->from; v.wirePin = l->out; v.wireOut = true; v.graph.links.erase(l); graphEdited(); }
            }
            else if (hoverNode)
            {
                if (in.shift || in.ctrl) { if (!v.selected.erase(hoverNode)) v.selected.insert(hoverNode); }
                else if (!v.selected.contains(hoverNode)) v.selected = { hoverNode };
                v.drag = Drag::Nodes;
            }
            else { v.drag = Drag::Box; if (!in.shift && !in.ctrl) v.selected.clear(); }
        }
        else if (over && (in.mousePressed[1] || in.mousePressed[2])) { v.drag = Drag::Pan; v.dragStart = mouse; v.moved = {}; }

        const Vec2 delta = v.drag == Drag::None ? Vec2{} : mouse - v.dragStart - v.moved;
        v.moved = v.moved + delta;
        if (v.drag == Drag::Pan)
        {
            v.pan = v.pan + delta * (1.0f / z);
            if (!in.mouseDown[1] && !in.mouseDown[2])
            {
                v.drag = Drag::None;
                if (in.mouseReleased[1] && v.moved.length() < 4.0f)
                {
                    const auto cut = [&](bool output) { return [&, output](const GraphLink& l) { return output ? l.from == hoverNode && l.out == hoverPin->name : l.to == hoverNode && l.in == hoverPin->name; }; };
                    if (hoverPin && std::erase_if(v.graph.links, cut(hoverOut))) graphEdited();
                    else if (!hoverPin && !hoverNode) { openAdd = true; v.addWire = false; v.addAt = toGraph(mouse); }
                }
            }
        }
        else if (v.drag == Drag::Nodes)
        {
            if (v.moved.length() > 3.0f)
                for (const u32 id : v.selected) if (GraphNode* n = v.graph.node(id)) n->pos = n->pos + delta * (1.0f / z);
            if (!in.mouseDown[0]) { v.drag = Drag::None; graphEdited(); }
        }
        else if (v.drag == Drag::Box && !in.mouseDown[0])
        {
            v.drag = Drag::None;
            const Rect pick{ (std::min)(mouse.x, v.dragStart.x), (std::min)(mouse.y, v.dragStart.y), std::abs(v.moved.x), std::abs(v.moved.y) };
            for (const GraphNode& n : v.graph.nodes)
                if (const Rect b = boxRect(n); b.x < pick.right() && b.right() > pick.x && b.y < pick.bottom() && b.bottom() > pick.y && v.moved.length() > 3.0f) v.selected.insert(n.id);
        }
        else if (v.drag == Drag::Wire && !in.mouseDown[0])
        {
            v.drag = Drag::None;
            if (hoverPin && hoverOut != v.wireOut)
            {
                const bool joined = v.wireOut ? v.graph.connect(v.wireNode, v.wirePin, hoverNode, hoverPin->name) : v.graph.connect(hoverNode, hoverPin->name, v.wireNode, v.wirePin);
                if (joined) graphEdited(); else notify("These two do not fit together");
            }
            else if (!hoverNode && over && v.moved.length() > 6.0f) { openAdd = v.addWire = true; v.addAt = toGraph(mouse); }
        }

        // ---- keys ----
        const auto remove = [&] { for (const u32 id : v.selected) v.graph.erase(id); v.selected.clear(); graphEdited(); };
        const auto copy = [&] {
            v.copiedNodes.clear();
            v.copiedLinks.clear();
            for (const GraphNode& n : v.graph.nodes) if (v.selected.contains(n.id)) v.copiedNodes.push_back(n);
            for (const GraphLink& l : v.graph.links) if (v.selected.contains(l.from) && v.selected.contains(l.to)) v.copiedLinks.push_back(l); };
        const auto paste = [&](Vec2 shift) {
            std::map<u32, u32> renamed;
            v.selected.clear();
            for (GraphNode n : v.copiedNodes) { renamed[n.id] = v.graph.nextId; n.id = v.graph.nextId++; n.pos = n.pos + shift; v.selected.insert(n.id); v.graph.nodes.push_back(std::move(n)); }
            for (const GraphLink& l : v.copiedLinks) v.graph.links.push_back({ renamed[l.from], l.out, renamed[l.to], l.in });
            graphEdited(); };
        const auto toggleBreak = [&](u32 id) { const std::pair key{ v.path, id }; if (!debug.breakpoints.erase(key)) debug.breakpoints.insert(key); };
        if (v.hasKeys && !m_ui.wantsKeyboard() && !m_flying)
        {
            if (in.ctrl && in.pressed('Z')) graphUndo(!in.shift);
            else if (in.ctrl && in.pressed('Y')) graphUndo(false);
            else if (in.ctrl && in.pressed('S')) saveGraph();
            else if (in.ctrl && in.pressed('A')) for (const GraphNode& n : v.graph.nodes) v.selected.insert(n.id);
            else if (in.ctrl && in.pressed('C')) copy();
            else if (in.ctrl && in.pressed('X')) { copy(); remove(); }
            else if (in.ctrl && in.pressed('V')) paste({ 30, 30 });
            else if (in.ctrl && in.pressed('D')) { copy(); paste({ 30, 30 }); }
            else if (in.pressed(VK_DELETE) && !v.selected.empty()) remove();
            else if (in.pressed(VK_F9)) for (const u32 id : v.selected) toggleBreak(id);
            else if (!in.ctrl && in.pressed('F')) v.fit = 2;
        }

        // ---- drawing ----
        ui::DrawList& dl = m_ui.draw();
        dl.pushClip(canvas);
        dl.rectFilled(canvas, rgba(20, 21, 25));
        if (v.zoom > 0.3f)
        {
            const f32 grid = 32.0f * v.zoom * s;
            for (f32 x = canvas.x + std::fmod(v.pan.x * z, grid); x < canvas.right(); x += grid) dl.line({ x, canvas.y }, { x, canvas.bottom() }, rgba(29, 31, 36));
            for (f32 y = canvas.y + std::fmod(v.pan.y * z, grid); y < canvas.bottom(); y += grid) dl.line({ canvas.x, y }, { canvas.right(), y }, rgba(29, 31, 36));
        }
        const auto recent = [&](f64 when) { return v.tracing ? static_cast<f32>(std::clamp(1.0 - (v.trace.now - when) / 0.6, 0.0, 1.0)) : 0.0f; };
        for (const GraphLink& l : v.graph.links)
        {
            const auto a = placeOf(l.from, l.out, true), b = placeOf(l.to, l.in, false);
            if (!a || !b) continue;
            const GraphPin* p = pinOf(boxes[l.from].out, l.out);
            const bool flow = p->type == PinType::Flow;
            f32 live = 0.0f;
            if (v.tracing)
            {
                const auto from = v.trace.nodes.find(l.from), to = v.trace.nodes.find(l.to);
                if (flow && to != v.trace.nodes.end() && (from == v.trace.nodes.end() || from->second <= to->second + 1e-3)) live = recent(to->second);
                if (!flow) if (const auto x = v.trace.values.find({ l.from, l.out }); x != v.trace.values.end()) live = recent(x->second.second);
            }
            wire(dl, *a, *b, live > 0.0f ? (flow ? st.accent : colorOf(p->type)) : faded(colorOf(p->type), v.tracing ? 0.4f : 0.75f), (flow ? 2.4f : 1.6f) * (std::max)(z, 0.6f) + live * 1.5f);
        }
        if (v.drag == Drag::Wire)
            if (const auto a = placeOf(v.wireNode, v.wirePin, v.wireOut))
                v.wireOut ? wire(dl, *a, mouse, st.accent, 2.2f * s) : wire(dl, mouse, *a, st.accent, 2.2f * s);

        const bool readable = v.zoom > 0.28f;
        const auto label = [&](Vec2 p, std::string_view t, u32 color) { if (readable) m_ui.drawText(dl, p, t, color, 1e9f, v.zoom); };
        for (const GraphNode& n : v.graph.nodes)
        {
            const Rect b = boxRect(n);
            const Box& box = boxes[n.id];
            m_ui.mark(std::format("node:{}", n.id), { b.x, b.y, b.w, head * v.zoom });
            for (usize i = 0; i < box.in.size(); ++i)  { const Vec2 p = pinAt(n, i, false); m_ui.mark(std::format("pin:{}.{}", n.id, box.in[i].name), { p.x - 1, p.y - 1, 2, 2 }); }
            for (usize i = 0; i < box.out.size(); ++i) { const Vec2 p = pinAt(n, i, true);  m_ui.mark(std::format("pin:{}.{}>", n.id, box.out[i].name), { p.x - 1, p.y - 1, 2, 2 }); }
            if (b.right() < canvas.x || b.x > canvas.right() || b.bottom() < canvas.y || b.y > canvas.bottom()) continue;
            const bool selected = v.selected.contains(n.id);
            const bool stopHere = stopped && debug.stops[0].path == v.path && debug.stops[0].node == n.id;
            if (const auto ran = v.trace.nodes.find(n.id); v.tracing && ran != v.trace.nodes.end())
                if (const f32 live = recent(ran->second); live > 0.0f) dl.rectFilled({ b.x - 3, b.y - 3, b.w + 6, b.h + 6 }, faded(st.accent, live * 0.7f));
            dl.rectFilled(b, rgba(38, 40, 47));
            dl.rectFilled({ b.x, b.y, b.w, head * v.zoom }, headerOf(n.kind));
            label({ b.x + 8.0f * z, b.y + (head - lineH) * 0.5f * v.zoom }, box.title, rgba(244, 244, 248));
            const u32 edge = stopHere ? rgba(255, 215, 70) : (n.id == v.errorNode ? rgba(245, 90, 70) : (selected ? rgba(120, 190, 255) : rgba(70, 74, 86)));
            dl.rect(b, edge, stopHere || selected || n.id == v.errorNode ? 2.0f : 1.0f);
            if (debug.breakpoints.contains(std::pair{ v.path, n.id })) dl.circleFilled({ b.x, b.y }, (std::max)(6.0f * z, 4.0f), rgba(225, 50, 45), 16);
            const auto drawPin = [&](Vec2 p, const GraphPin& pin, bool wired) {
                const f32 size = 4.6f * (std::max)(z, 0.35f) * (hoverPin && hoverNode == n.id && hoverPin->name == pin.name && (p.x == b.x) != hoverOut ? 1.5f : 1.0f);
                if (pin.type == PinType::Flow) dl.triangle({ p.x - size, p.y - size * 1.2f }, { p.x + size * 1.2f, p.y }, { p.x - size, p.y + size * 1.2f }, wired ? colorOf(pin.type) : rgba(140, 142, 150));
                else { dl.circleFilled(p, size, colorOf(pin.type), 12); if (!wired) dl.circleFilled(p, size * 0.55f, rgba(38, 40, 47), 10); } };
            for (usize i = 0; i < box.in.size(); ++i)
            {
                const Vec2 p = pinAt(n, i, false);
                const bool wired = std::any_of(v.graph.links.begin(), v.graph.links.end(), [&](const GraphLink& l) { return l.to == n.id && l.in == box.in[i].name; });
                label({ p.x + 9.0f * z, p.y - lineH * 0.5f * v.zoom }, labelOf(n, box.in[i], true), wired ? st.text : st.textDim);
                drawPin(p, box.in[i], wired);
            }
            for (usize i = 0; i < box.out.size(); ++i)
            {
                const Vec2 p = pinAt(n, i, true);
                const bool wired = std::any_of(v.graph.links.begin(), v.graph.links.end(), [&](const GraphLink& l) { return l.from == n.id && l.out == box.out[i].name; });
                const std::string t = labelOf(n, box.out[i], false);
                label({ p.x - 9.0f * z - m_ui.textWidth(t) * v.zoom, p.y - lineH * 0.5f * v.zoom }, t, st.text);
                drawPin(p, box.out[i], wired);
            }
        }
        // Values above everything, so that no node hides them.
        if (v.tracing && readable)
            for (const auto& [pin, value] : v.trace.values)
                if (const auto p = placeOf(pin.first, pin.second, true))
                {
                    const std::string t = shortened(value.first, 26);
                    const f32 w = m_ui.textWidth(t) * v.zoom, h = lineH * v.zoom;
                    dl.rectFilled({ p->x + 8.0f * z, p->y - h * 1.15f, w + 8.0f * z, h * 1.1f }, rgba(14, 15, 18, 225));
                    m_ui.drawText(dl, { p->x + 12.0f * z, p->y - h * 1.1f }, t, recent(value.second) > 0.0f ? rgba(255, 226, 130) : rgba(170, 170, 160), 1e9f, v.zoom);
                }
        if (v.drag == Drag::Box) dl.rect({ (std::min)(mouse.x, v.dragStart.x), (std::min)(mouse.y, v.dragStart.y), std::abs(v.moved.x), std::abs(v.moved.y) }, st.accent);
        const auto nameOf = [&](ecs::EntityId e) { return m_scene.isValid(e) ? std::string(m_scene.name(e)) : std::string("It"); };
        std::string state;
        u32 stateColor = st.textDim;
        if (!v.error.empty()) { state = v.error; stateColor = rgba(245, 120, 95); }
        else if (stopped && debug.stops[0].path == v.path) { state = std::format("{} stopped {}", nameOf(debug.stops[0].entity), debug.stops[0].suspended ? "before the marked node" : "behind this event"); stateColor = rgba(255, 215, 70); }
        else if (v.tracing) { state = std::format("Watching {}", nameOf(v.watched)); stateColor = rgba(120, 220, 140); }
        else if (m_playing && !debug.graphs) state = "Values are not watched (--no-graph-debug)";
        else state = std::format("{} nodes", v.graph.nodes.size());
        m_ui.drawText(dl, { canvas.x + 10.0f * s, canvas.y + 8.0f * s }, state, stateColor);
        dl.rect(canvas, st.border);
        dl.popClip();

        // ---- adding a node ----
        if (addPressed) { openAdd = true; v.addWire = false; v.addAt = toGraph({ canvas.x + canvas.w * 0.4f, canvas.y + canvas.h * 0.4f }); }
        if (openAdd) { graphChoices(); v.search.clear(); v.highlighted = 0; m_ui.openPopup("##lgAdd"); v.focusSearch = true; }
        if (m_ui.beginPopup("##lgAdd", 330.0f * s))
        {
            if (v.focusSearch) { m_ui.focusText("##lgSearch", ""); v.focusSearch = false; }
            const std::string* typing = m_ui.typing("##lgSearch");
            const std::string now = typing ? *typing : v.search;
            const bool enter = typing && in.pressed(VK_RETURN);
            m_ui.inputText("##lgSearch", v.search, true);
            if (now.empty()) m_ui.drawText(m_ui.draw(), { m_ui.lastItem().rect.x + 8.0f * s, m_ui.lastItem().rect.y + st.framePadding }, "Search...", st.textDim);
            // Names that begin with it first.
            std::vector<const LogicGraphView::Choice*> found;
            const PinType wanted = [&] { const Box& b = boxes[v.wireNode]; const GraphPin* p = v.addWire ? pinOf(v.wireOut ? b.out : b.in, v.wirePin) : nullptr; return p ? p->type : PinType::Any; }();
            const auto fits = [&](const GraphNode& n) -> std::string {  // the pin a dragged wire would go to
                std::vector<GraphPin> i, o;
                graphPins(n, i, o);
                for (const GraphPin& p : v.wireOut ? i : o) if ((p.type == PinType::Flow) == (wanted == PinType::Flow)) return p.name;
                return {}; };
            for (const auto& c : v.choices) if (contains(c.label, now) && (!v.addWire || !fits(c.node).empty())) found.push_back(&c);
            const auto rank = [&](const LogicGraphView::Choice* c) { return now.empty() ? 0 : (c->label.size() == now.size() ? 0 : (contains(std::string_view(c->label).substr(0, now.size()), now) ? 1 : 2)); };
            std::stable_sort(found.begin(), found.end(), [&](auto* a, auto* b) { return rank(a) < rank(b); });
            constexpr usize kShown = 16;
            if (in.pressed(VK_DOWN)) ++v.highlighted;
            if (in.pressed(VK_UP)) --v.highlighted;
            v.highlighted = std::clamp(v.highlighted, 0, (std::max)(static_cast<i32>((std::min)(found.size(), kShown)) - 1, 0));
            const LogicGraphView::Choice* chosen = nullptr;
            for (usize i = 0; i < found.size() && i < kShown; ++i)
            {
                m_ui.pushId(static_cast<u64>(i) + 1);
                if (m_ui.menuItem(found[i]->label, found[i]->group, static_cast<i32>(i) == v.highlighted)) chosen = found[i];
                m_ui.tooltip(found[i]->help);
                m_ui.popId();
            }
            if (found.size() > kShown) m_ui.textDim(std::format("and {} more: type a part of the name", found.size() - kShown));
            if (found.empty()) m_ui.textDim("Nothing has this name");
            if (in.pressed(VK_ESCAPE)) m_ui.closeCurrentPopup();
            if (enter && !found.empty()) { chosen = found[static_cast<usize>(v.highlighted)]; m_ui.closeCurrentPopup(); }
            if (chosen)
            {
                GraphNode n = chosen->node;
                n.id  = v.graph.nextId++;
                n.pos = v.addAt;
                const u32 id = n.id;
                const std::string pin = v.addWire ? fits(n) : std::string();
                v.graph.nodes.push_back(std::move(n));
                if (v.addWire) (void)(v.wireOut ? v.graph.connect(v.wireNode, v.wirePin, id, pin) : v.graph.connect(id, pin, v.wireNode, v.wirePin));
                v.selected = { id };
                v.hasKeys = true;
                graphEdited();
            }
            m_ui.endPopup();
        }

        drawGraphSide(side);
    }

    // The selected node, or else the graph's variables and properties.
    void EditorApp::drawGraphSide(const Rect& side)
    {
        LogicGraphView& v = m_logicGraph;
        const ui::Style& st = m_ui.style();
        m_ui.beginPanel("##lgSide", side, true, st.panelBg);

        const auto valueEditor = [&](const std::string& name, JsonValue& value, bool optional) {
            // The kind of the value, then the value.
            static const std::vector<std::string> kinds{ "(none)", "Number", "Text", "True / False", "Vector", "List" };
            const i32 before = value.isNumber() ? 1 : (value.isString() ? 2 : (value.isBool() ? 3 : (value.isArray() ? (value.size() == 3 && value[usize{ 0 }].isNumber() ? 4 : 5) : 0)));
            i32 kind = before;
            bool changed = false;
            m_ui.pushId(name);
            if (m_ui.combo(name, kind, kinds) && kind != before)
            {
                const JsonValue fresh[] = { {}, 0.0, "", false, JsonValue::Array{ 0.0, 0.0, 0.0 }, JsonValue::Array{} };
                value = fresh[kind];
                changed = true;
            }
            if (optional) m_ui.tooltip("(none) leaves it out");
            if (kind == 1) { std::string t = std::format("{:.9g}", value.asNumber()); if (m_ui.inputText("##number", t, true)) { char* end = nullptr; const f64 x = std::strtod(t.c_str(), &end); if (end != t.c_str()) { value = x; changed = true; } } }
            if (kind == 2) { std::string t = value.asString(); if (m_ui.inputText("##text", t, true)) { value = t; changed = true; } }
            if (kind == 3) { bool b = value.asBool(); if (m_ui.checkbox("true##bool", b)) { value = b; changed = true; } }
            if (kind == 4)
            {
                std::string t = std::format("{:.6g}, {:.6g}, {:.6g}", value[usize{ 0 }].asNumber(), value[usize{ 1 }].asNumber(), value[usize{ 2 }].asNumber());
                f32 x = 0, y = 0, w = 0;
                if (m_ui.inputText("##vector", t, true) && sscanf_s(t.c_str(), "%f ,%f ,%f", &x, &y, &w) == 3) { value = JsonValue::Array{ x, y, w }; changed = true; }
            }
            if (kind == 5) m_ui.textDim(value.size() ? shown(value) : "empty; Make List makes others");
            m_ui.popId();
            return changed; };

        GraphNode* n = v.selected.size() == 1 ? v.graph.node(*v.selected.begin()) : nullptr;
        if (n)
        {
            m_ui.heading(shortened(graphTitle(*n), 34));
            std::string help;
            for (const GraphKind& k : graphKinds()) if (k.kind == n->kind) help = k.help;
            if (n->kind == "call") for (const ScriptFunction& f : scriptFunctions()) if (f.name == n->name) help = f.help;
            m_ui.textWrapped(help, st.textDim);
            if (n->id == v.errorNode && !v.error.empty()) m_ui.textWrapped(v.error, rgba(245, 120, 95));
            m_ui.spacing();
            bool changed = false;
            const std::string& k = n->kind;
            const bool named = k == "message" || k == "function" || k == "send" || k == "get" || k == "set" || k == "field" || k == "setField" || k == "member" || k == "setMember" ||
                               k == "call" || k == "callOn" || k == "expression" || k == "comment" || k == "op";
            if (named) changed |= m_ui.inputText(k == "expression" ? "Script" : (k == "comment" ? "Text" : (k == "op" ? "Operator" : "Name")), n->name);
            if (k == "field" || k == "setField") m_ui.textDim("Component.field");
            if (k == "sequence" || k == "list" || k == "choice")
            {
                i32 count = std::atoi(n->name.c_str());
                if (m_ui.dragInt("Count", count, 0.1f, k == "list" ? 0 : (k == "choice" ? 1 : 2), k == "list" ? 16 : 8)) { n->name = std::to_string(count); changed = true; }
            }
            if (k == "message" || k == "function" || k == "send" || k == "callOn" || k == "super" || (k == "call" && (n->name == "log" || std::none_of(v.choices.begin(), v.choices.end(), [&](const auto& c) { return c.group == "Functions" && c.label == n->name; }))))
            {
                std::string params = joined(n->params);
                if (m_ui.inputText("Values", params)) { n->params = split(params); changed = true; }
                m_ui.tooltip("Names of the values it takes, with commas between them");
            }
            if (k == "set" || k == "setField" || k == "setMember" || k == "setIndex")
            {
                static const std::vector<std::string> ops{ "=", "+=", "-=", "*=", "/=" };
                i32 op = n->params.empty() ? 0 : static_cast<i32>(std::find(ops.begin(), ops.end(), n->params[0]) - ops.begin());
                if (m_ui.combo("How", op, ops)) { n->params = op == 0 ? std::vector<std::string>{} : std::vector<std::string>{ ops[static_cast<usize>(op)] }; changed = true; }
            }
            if (k == "message" || k == "function" || k == "start" || k == "update" || k == "stop")
            {
                changed |= m_ui.checkbox("Replaces the parent's", n->replaces);
                m_ui.tooltip("Else both run: first that of the parent class, then this one");
            }
            std::vector<GraphPin> in, out;
            graphPins(*n, in, out);
            const u32 id = n->id;
            for (const GraphPin& p : in)
            {
                if (p.type == PinType::Flow || std::any_of(v.graph.links.begin(), v.graph.links.end(), [&](const GraphLink& l) { return l.to == id && l.in == p.name; })) continue;
                const auto own = n->values.find(p.name);
                JsonValue value = own == n->values.end() ? p.value : own->second;
                if (valueEditor(p.name, value, p.optional)) { if (value.isNull()) n->values.erase(p.name); else n->values[p.name] = value; changed = true; }
            }
            if (k != "comment")
            {
                const std::pair key{ v.path, id };
                bool stop = scriptDebugger().breakpoints.contains(key);
                if (m_ui.checkbox("Stop here", stop)) { if (stop) scriptDebugger().breakpoints.insert(key); else scriptDebugger().breakpoints.erase(key); }
                m_ui.tooltip("F9: the game pauses when it gets to this node");
            }
            if (changed) graphEdited();
        }
        else if (v.selected.size() > 1) m_ui.textDim(std::format("{} nodes", v.selected.size()));
        else
        {
            m_ui.heading("Variables");
            bool changed = false;
            usize gone = v.graph.variables.size();
            for (usize i = 0; i < v.graph.variables.size(); ++i)
            {
                auto& [name, value] = v.graph.variables[i];
                m_ui.pushId(static_cast<u64>(i) + 100);
                std::string renamed = name;
                if (m_ui.inputText("Name", renamed) && !renamed.empty() && renamed != name)
                {
                    for (GraphNode& x : v.graph.nodes) if ((x.kind == "get" || x.kind == "set") && x.name == name) x.name = renamed;
                    name = renamed;
                    changed = true;
                }
                changed |= valueEditor("Starts as", value, false);
                if (m_ui.button("Remove##variable")) gone = i;
                m_ui.separator();
                m_ui.popId();
            }
            if (gone < v.graph.variables.size()) { v.graph.variables.erase(v.graph.variables.begin() + static_cast<std::ptrdiff_t>(gone)); changed = true; }
            if (m_ui.button("Add Variable"))
            {
                std::string name = "value";
                for (i32 i = 2; std::any_of(v.graph.variables.begin(), v.graph.variables.end(), [&](const auto& x) { return x.first == name; }); ++i) name = std::format("value{}", i);
                v.graph.variables.emplace_back(name, 0.0);
                changed = true;
            }
            m_ui.tooltip("Every entity has its own; not seen in the inspector. Properties belong to the class: class editor.");
            if (!v.graph.properties.empty())
            {
                m_ui.spacing();
                m_ui.heading("Properties");
                for (const JsonValue& p : v.graph.properties) m_ui.textDim(std::format("{} : {}{}", p["name"].asString(), p["type"].asString(), p["default"].isNull() ? "" : " = " + shown(p["default"])));
            }
            if (changed) graphEdited();
        }
        m_ui.endPanel();
    }
}
