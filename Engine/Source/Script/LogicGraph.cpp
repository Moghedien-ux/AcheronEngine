#include <Acheron/Script/LogicGraph.h>
#include "ScriptAst.h"
#include "ScriptNatives.h"
#include <Acheron/Core/JsonWriter.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <format>
#include <optional>
#include <unordered_map>

namespace acheron::script
{
    namespace
    {
        constexpr std::string_view kFormat = "AcheronLogicGraph";
        constexpr usize kMaxStatements = 20000;

        constexpr GraphKind kKinds[] = {
            { "start", "On Start", "Events", "When the entity comes into the game" },
            { "update", "On Update", "Events", "Every frame, or less often far from the player" },
            { "stop", "On Stop", "Events", "When it goes away" },
            { "message", "On Message", "Events", "When this message arrives" },
            { "function", "Function", "Events", "Can be called from here, from child classes and from other entities" },
            { "return", "Return", "Flow", "Ends the function or event" },
            { "branch", "Branch", "Flow", "One way or the other" },
            { "sequence", "Sequence", "Flow", "One after the other" },
            { "while", "While", "Flow", "Again and again as long as it is true" },
            { "foreach", "For Each", "Flow", "Once for every element of a list, or for 0, 1, 2 ... below a number" },
            { "break", "Break", "Flow", "Leaves the loop" },
            { "continue", "Continue", "Flow", "Goes on with the next round of the loop" },
            { "super", "Parent's Event", "Flow", "What the parent class does for this event" },
            { "wait", "Wait", "Time", "Goes on after some seconds; everything else runs meanwhile" },
            { "waitFrame", "Wait a Frame", "Time", "Goes on in the next frame" },
            { "waitUntil", "Wait Until", "Time", "Goes on as soon as it is true" },
            { "after", "After", "Time", "Does 'later' after some seconds; 'then' goes on at once" },
            { "every", "Every", "Time", "Does 'body' again and again; Break ends it" },
            { "send", "Send Message", "Messages", "To an entity; without one, to everybody who listens" },
            { "say", "Say", "Story", "A line of a conversation; goes on when the player has read it, or after some seconds. No speaker: this entity" },
            { "choice", "Choice", "Story", "The player chooses an answer and its way runs; then it goes on at 'then'. With 'if', only while that is true" },
            { "get", "Get", "Values", "A variable, a property, a part of the class, self" },
            { "set", "Set", "Values", "Changes a variable or property" },
            { "keep", "Keep", "Values", "Works a value out here and holds it; without it, a value is worked out anew wherever it is used" },
            { "field", "Get Field", "Values", "A field of a component" },
            { "setField", "Set Field", "Values", "Changes a field of a component" },
            { "member", "Get From", "Values", "x, y, z of a vector, count of a list, a property or variable of another entity" },
            { "setMember", "Set In", "Values", "Changes a property or variable of another entity" },
            { "index", "Element", "Values", "An element of a list; the first is 0" },
            { "setIndex", "Set Element", "Values", "Changes an element of a list" },
            { "list", "Make List", "Values", "A list of these values" },
            { "value", "Value", "Values", "A number, text, true or false, or a vector" },
            { "op", "Operator", "Math", "+ - * / % == != < <= > >= and or" },
            { "not", "Not", "Math", "True when it is false" },
            { "negate", "Negate", "Math", "Minus" },
            { "choose", "Choose", "Math", "a if it is true, else b" },
            { "expression", "Expression", "Math", "A line of script; a, b, c and d are inputs" },
            { "call", "Call", "Functions", "A function of the engine, of this graph or of a parent class" },
            { "callOn", "Call On", "Functions", "A function in the logic of another entity" },
            { "comment", "Comment", "Other", "A note" },
        };

        // Functions that do something; all others only give a value and need no place in the flow.
        constexpr std::string_view kActions[] = {
            "add", "addCameraShake", "addComponent", "addEffect", "addFact", "addForce", "addImpulse", "aimAt", "alert", "attachTo", "beginQuest", "bendTo",
            "bestPlace", "breakAt", "breakJoint", "changeAttribute", "claimPlace", "clear", "dash", "destroy", "destroySelf", "drive", "emitBurst", "emitBurstAt",
            "explode", "face", "fallDown", "forget", "hideUi", "hitStop", "hostGame", "insert", "joinGame", "jolt", "jump", "know", "land", "leaveGame",
            "leavePlace", "leaveRide", "listen", "loadGame", "loadLevel", "lockCamera", "log", "lookAt", "makeNoise", "markOnMap", "mixSnapshot", "move", "moveTo", "patrolPlace",
            "playAction", "playCutscene", "playFilm", "playMusic", "playOneShot", "playSound", "playSoundAt", "playSprite", "playUi", "pushBody", "quitGame", "remove",
            "removeAt", "removeComponent", "removeEffect", "restartEffect", "restartLevel", "revealMap", "rideIn", "root", "rotate", "saveGame", "searchGames", "setAnimParam",
            "setAnimSpeed", "setAnimTrigger", "setAnimWave", "setBusVolume", "setDecalEmissive", "setDynamicBoneStrength", "setDynamicBoneWind", "setEffectValue",
            "setEmitterPlaying", "setFact", "setJointMotor", "setJointTarget", "setLanguage", "setLever", "setLightIntensity", "setMood", "setMorph", "setMusic",
            "setPos", "setQuest", "setRot", "setScale", "setSoundValue", "setSpin", "setStance", "setTile", "setTimeScale", "setUiList", "setUiValue", "setVelocity",
            "shatter", "showUi", "spawn", "spawnPrefab", "speak", "standUp", "stopAction", "stopAiming", "stopCutscene", "stopFilm", "stopMoving", "stopMusic", "stopOneShot",
            "stopSound", "subtitle", "teleport", "translate", "turnTo", "usePlace", "vibrate", "watch", "watchFact" };
        static_assert(std::is_sorted(std::begin(kActions), std::end(kActions)));

        struct Operator { std::string_view text; Tok tok; };
        constexpr Operator kOperators[] = {
            { "+", Tok::Plus }, { "-", Tok::Minus }, { "*", Tok::Star }, { "/", Tok::Slash }, { "%", Tok::Percent }, { "==", Tok::Eq }, { "!=", Tok::Neq },
            { "<", Tok::Lt }, { "<=", Tok::Le }, { ">", Tok::Gt }, { ">=", Tok::Ge }, { "and", Tok::And }, { "or", Tok::Or } };
        constexpr Operator kAssignments[] = { { "=", Tok::Assign }, { "+=", Tok::PlusAssign }, { "-=", Tok::MinusAssign }, { "*=", Tok::StarAssign }, { "/=", Tok::SlashAssign } };

        // The names between the brackets of "clamp(x, low, high): ...".
        std::vector<std::string> valuesOf(std::string_view help)
        {
            std::vector<std::string> out;
            const usize open = help.find('('), close = help.find(')');
            if (open == std::string_view::npos || close == std::string_view::npos) return out;
            std::string word;
            for (const char c : help.substr(open + 1, close - open))
            {
                if (c != ',' && c != ')') { if (c != ' ' || !word.empty()) word.push_back(c); continue; }
                if (!word.empty() && word != "...") out.push_back(word);
                word.clear();
            }
            return out;
        }

        // Which of a, b, c, d an expression uses.
        std::vector<std::string> inputsOf(std::string_view expression)
        {
            const auto letter = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'; };
            bool used[4]{};
            char quote = 0;
            for (usize i = 0; i < expression.size(); ++i)
            {
                const char c = expression[i];
                if (quote) { if (c == '\\') ++i; else if (c == quote) quote = 0; continue; }
                if (c == '"' || c == '\'') { quote = c; continue; }
                if (c < 'a' || c > 'd' || (i && (letter(expression[i - 1]) || expression[i - 1] == '.')) || (i + 1 < expression.size() && letter(expression[i + 1]))) continue;
                used[c - 'a'] = true;
            }
            std::vector<std::string> out;
            for (i32 i = 0; i < 4; ++i) if (used[i]) out.emplace_back(1, static_cast<char>('a' + i));
            return out;
        }

        const GraphPin* findPin(const std::vector<GraphPin>& pins, std::string_view name)
        {
            const auto it = std::find_if(pins.begin(), pins.end(), [&](const GraphPin& p) { return p.name == name; });
            return it == pins.end() ? nullptr : &*it;
        }
    }

    // ---- the graph --------------------------------------------------------------------------------------------------
    std::span<const GraphKind> graphKinds() { return kKinds; }

    std::vector<ScriptFunction> scriptFunctions()
    {
        std::vector<ScriptFunction> out;
        for (const Native& n : natives()) out.push_back({ n.name, n.help, isAction(n.name) });
        return out;
    }

    GraphNode* LogicGraph::node(u32 id)
    {
        const auto it = std::find_if(nodes.begin(), nodes.end(), [&](const GraphNode& n) { return n.id == id; });
        return it == nodes.end() ? nullptr : &*it;
    }
    const GraphNode* LogicGraph::node(u32 id) const { return const_cast<LogicGraph*>(this)->node(id); }

    void LogicGraph::erase(u32 id)
    {
        std::erase_if(nodes, [&](const GraphNode& n) { return n.id == id; });
        std::erase_if(links, [&](const GraphLink& l) { return l.from == id || l.to == id; });
    }

    void LogicGraph::dropLooseLinks()
    {
        std::erase_if(links, [&](const GraphLink& l) {
            const GraphNode *a = node(l.from), *b = node(l.to);
            if (!a || !b) return true;
            std::vector<GraphPin> ai, ao, bi, bo;
            graphPins(*a, ai, ao);
            graphPins(*b, bi, bo);
            const GraphPin *o = findPin(ao, l.out), *i = findPin(bi, l.in);
            return !o || !i || (o->type == PinType::Flow) != (i->type == PinType::Flow);
        });
    }

    bool LogicGraph::connect(u32 from, const std::string& out, u32 to, const std::string& in)
    {
        const GraphNode *a = node(from), *b = node(to);
        if (!a || !b || from == to) return false;
        std::vector<GraphPin> ai, ao, bi, bo;
        graphPins(*a, ai, ao);
        graphPins(*b, bi, bo);
        const GraphPin *o = findPin(ao, out), *i = findPin(bi, in);
        if (!o || !i || (o->type == PinType::Flow) != (i->type == PinType::Flow)) return false;
        const bool flow = o->type == PinType::Flow;
        std::erase_if(links, [&](const GraphLink& l) { return flow ? l.from == from && l.out == out : l.to == to && l.in == in; });
        links.push_back({ from, out, to, in });
        return true;
    }

    void graphPins(const GraphNode& n, std::vector<GraphPin>& in, std::vector<GraphPin>& out)
    {
        using P = PinType;
        in.clear();
        out.clear();
        const auto flowIn  = [&] { in.push_back({ "do", P::Flow, false, {} }); };
        const auto flowOut = [&](const char* name) { out.push_back({ name, P::Flow, false, {} }); };
        const auto value   = [&](std::string name, P type = P::Any, JsonValue v = {}, bool optional = false) { in.push_back({ std::move(name), type, optional, std::move(v) }); };
        const auto gives   = [&](std::string name, P type = P::Any) { out.push_back({ std::move(name), type, false, {} }); };
        const std::string& k = n.kind;

        if (k == "start" || k == "stop") flowOut("then");
        else if (k == "update") { flowOut("then"); gives("dt", P::Number); }
        else if (k == "message") { flowOut("then"); for (const auto& p : n.params) gives(p); gives("sender", P::Entity); }
        else if (k == "function") { flowOut("then"); for (const auto& p : n.params) gives(p); }
        else if (k == "return") { flowIn(); value("value", P::Any, {}, true); }
        else if (k == "branch") { flowIn(); value("if", P::Bool); flowOut("true"); flowOut("false"); }
        else if (k == "sequence")
        {
            flowIn();
            const i32 count = std::clamp(std::atoi(n.name.c_str()), 2, 8);
            for (i32 i = 1; i <= count; ++i) flowOut(std::to_string(i).c_str());
        }
        else if (k == "while") { flowIn(); value("while", P::Bool); flowOut("body"); flowOut("done"); }
        else if (k == "foreach") { flowIn(); value("in"); flowOut("body"); gives("element"); flowOut("done"); }
        else if (k == "break" || k == "continue") flowIn();
        else if (k == "super") { flowIn(); for (const auto& p : n.params) value(p); flowOut("then"); }
        else if (k == "wait") { flowIn(); value("seconds", P::Number, 1.0); flowOut("then"); }
        else if (k == "waitFrame") { flowIn(); flowOut("then"); }
        else if (k == "waitUntil") { flowIn(); value("until", P::Bool); flowOut("then"); }
        else if (k == "after") { flowIn(); value("seconds", P::Number, 1.0); flowOut("then"); flowOut("later"); }
        else if (k == "every") { flowIn(); value("seconds", P::Number, 1.0); flowOut("then"); flowOut("body"); }
        else if (k == "send")
        {
            flowIn();
            value("to", P::Entity, {}, true);
            for (const auto& p : n.params) value(p);
            value("after", P::Number, {}, true);
            flowOut("then");
        }
        else if (k == "say") { flowIn(); value("speaker", P::Any, {}, true); value("text", P::Any, "..."); value("voice", P::Any, {}, true); value("seconds", P::Number, {}, true); flowOut("then"); }
        else if (k == "choice")
        {
            flowIn();
            value("speaker", P::Any, {}, true);
            value("question", P::Any, {}, true);
            const i32 count = std::clamp(std::atoi(n.name.c_str()), 1, 8);
            for (i32 i = 1; i <= count; ++i) { value(std::format("answer {}", i), P::Any, "..."); value(std::format("if {}", i), P::Bool, {}, true); }
            for (i32 i = 1; i <= count; ++i) flowOut(std::to_string(i).c_str());
            flowOut("then");
        }
        else if (k == "get") gives("value");
        else if (k == "set") { flowIn(); value("value"); flowOut("then"); }
        else if (k == "keep") { flowIn(); value("value"); flowOut("then"); gives("value"); }
        else if (k == "field") { value("entity", P::Entity, {}, true); gives("value"); }
        else if (k == "setField") { flowIn(); value("entity", P::Entity, {}, true); value("value"); flowOut("then"); }
        else if (k == "member") { value("from"); gives("value"); }
        else if (k == "setMember") { flowIn(); value("entity", P::Entity); value("value"); flowOut("then"); }
        else if (k == "index") { value("list", P::List); value("index", P::Number, 0.0); gives("value"); }
        else if (k == "setIndex") { flowIn(); value("list", P::List); value("index", P::Number, 0.0); value("value"); flowOut("then"); }
        else if (k == "list")
        {
            const i32 count = std::clamp(std::atoi(n.name.c_str()), 0, 16);
            for (i32 i = 0; i < count; ++i) value(std::to_string(i));
            gives("list", P::List);
        }
        else if (k == "value") { value("value", P::Any, 0.0); gives("value"); }
        else if (k == "op")
        {
            value("a", P::Any, 0.0);
            value("b", P::Any, 0.0);
            const bool truth = n.name.size() == 2 || n.name == "<" || n.name == ">" || n.name == "and";
            gives("value", truth ? P::Bool : P::Any);
        }
        else if (k == "not") { value("a", P::Bool); gives("value", P::Bool); }
        else if (k == "negate") { value("a"); gives("value"); }
        else if (k == "choose") { value("if", P::Bool); value("a"); value("b"); gives("value"); }
        else if (k == "expression") { for (auto& i : inputsOf(n.name)) value(std::move(i)); gives("value"); }
        else if (k == "call")
        {
            const i32 f = n.replaces ? -1 : findNative(n.name);  // replaces: a function of its own with the name of one of the engine
            if (f < 0)
            {
                flowIn();
                for (const auto& p : n.params) value(p, P::Any, {}, true);
                flowOut("then");
                gives("result");
                return;
            }
            const Native& native = natives()[static_cast<usize>(f)];
            const bool action = isAction(native.name);
            if (action) { flowIn(); flowOut("then"); }
            if (native.entity) value("entity", P::Entity, {}, true);
            std::vector<std::string> names = valuesOf(native.help);
            if (names.empty()) names = n.params;  // log(...)
            names.resize((std::min)(names.size(), static_cast<usize>(native.maxArgs)));
            for (usize i = 0; i < names.size(); ++i) value(names[i] == "entity" && native.entity ? "other" : names[i], P::Any, {}, i >= native.minArgs);
            gives("result");
        }
        else if (k == "callOn") { flowIn(); value("entity", P::Entity); for (const auto& p : n.params) value(p, P::Any, {}, true); flowOut("then"); gives("result"); }
    }

    std::string graphTitle(const GraphNode& n)
    {
        const auto it = std::find_if(std::begin(kKinds), std::end(kKinds), [&](const GraphKind& k) { return k.kind == n.kind; });
        const std::string title(it == std::end(kKinds) ? std::string_view(n.kind) : it->title);
        if (n.kind == "message") return "On " + n.name;
        if (n.kind == "send") return "Send " + n.name;
        if (n.kind == "call" || n.kind == "get" || n.kind == "field" || n.kind == "expression" || n.kind == "comment") return n.name.empty() ? title : n.name;
        if (n.kind == "callOn") return "." + n.name + "()";
        if (n.kind == "member") return "." + n.name;
        if (n.kind == "op") return "a " + n.name + " b";
        if (n.kind == "set" || n.kind == "setField" || n.kind == "setMember") return std::format("{} {}", n.name, n.params.empty() ? "=" : n.params[0]);
        if (n.kind == "function") return "Function " + n.name;
        return title;
    }

    // ---- files ------------------------------------------------------------------------------------------------------
    bool isGraphSource(std::string_view source)
    {
        const usize at = source.find_first_not_of(" \t\r\n");
        return at != std::string_view::npos && source[at] == '{' && source.find(kFormat) != std::string_view::npos;
    }

    bool readGraph(const std::string& source, LogicGraph& out, std::string& error)
    {
        out = {};
        const auto parsed = JsonValue::parse(source);
        if (!parsed) { error = "this is not a logic graph"; return false; }
        const JsonValue& doc = *parsed;
        if (doc["format"].asString() != kFormat) { error = "this is not a logic graph"; return false; }
        out.properties = doc["properties"].asArray();
        for (const JsonValue& v : doc["variables"].asArray()) out.variables.emplace_back(v["name"].asString(), v["value"]);
        for (const JsonValue& v : doc["nodes"].asArray())
        {
            GraphNode n;
            n.id       = v["id"].asUint();
            n.kind     = v["kind"].asString();
            n.name     = v["name"].asString();
            n.pos      = { v["pos"][usize{ 0 }].asFloat(), v["pos"][usize{ 1 }].asFloat() };
            n.replaces = v["override"].asBool();
            for (const JsonValue& p : v["params"].asArray()) n.params.push_back(p.asString());
            for (const auto& [name, x] : v["values"].asObject()) n.values[name] = x;
            if (n.id == 0 || out.node(n.id)) { error = std::format("Node {}: this number is used twice or missing", n.id); return false; }
            out.nextId = (std::max)(out.nextId, n.id + 1);
            out.nodes.push_back(std::move(n));
        }
        for (const JsonValue& v : doc["links"].asArray())
            out.links.push_back({ v[usize{ 0 }].asUint(), v[usize{ 1 }].asString(), v[usize{ 2 }].asUint(), v[usize{ 3 }].asString() });
        return true;
    }

    std::string writeGraph(const LogicGraph& g)
    {
        JsonValue::Object doc;
        doc["format"]  = std::string(kFormat);
        doc["version"] = 1;
        if (!g.properties.empty()) doc["properties"] = g.properties;
        JsonValue::Array variables, nodes, links;
        for (const auto& [name, value] : g.variables)
        {
            JsonValue::Object v;
            v["name"]  = name;
            v["value"] = value;
            variables.push_back(std::move(v));
        }
        for (const GraphNode& n : g.nodes)
        {
            JsonValue::Object v;
            v["id"]   = n.id;
            v["kind"] = n.kind;
            if (!n.name.empty()) v["name"] = n.name;
            v["pos"] = JsonValue::Array{ std::round(n.pos.x), std::round(n.pos.y) };
            if (n.replaces) v["override"] = true;
            if (!n.params.empty()) { JsonValue::Array p; for (const auto& x : n.params) p.push_back(x); v["params"] = std::move(p); }
            if (!n.values.empty()) { JsonValue::Object x; for (const auto& [name, value] : n.values) x[name] = value; v["values"] = std::move(x); }
            nodes.push_back(std::move(v));
        }
        for (const GraphLink& l : g.links) links.push_back(JsonValue::Array{ l.from, l.out, l.to, l.in });
        if (!variables.empty()) doc["variables"] = std::move(variables);
        doc["nodes"] = std::move(nodes);
        doc["links"] = std::move(links);
        return json::write(JsonValue(std::move(doc)), true);
    }

    std::string graphTemplate(const std::string& className)
    {
        LogicGraph g;
        const auto add = [&](const char* kind, const char* name, Vec2 pos) -> GraphNode& { g.nodes.push_back({ g.nextId++, kind, name, pos, {}, {}, false }); return g.nodes.back(); };
        add("start", "", { 40, 40 });
        GraphNode& hello = add("call", "log", { 300, 40 });
        hello.params = { "1" };
        hello.values["1"] = className + " is here";
        add("update", "", { 40, 200 });
        GraphNode& turn = add("call", "rotate", { 520, 200 });
        turn.values["axis"] = JsonValue::Array{ 0.0, 1.0, 0.0 };
        GraphNode& speed = add("op", "*", { 300, 260 });
        speed.values["b"] = 45.0;
        g.links = { { 1, "then", 2, "do" }, { 3, "then", 4, "do" }, { 3, "dt", 5, "a" }, { 5, "value", 4, "degrees" } };
        return writeGraph(g);
    }

    bool isAction(std::string_view name) { return std::binary_search(std::begin(kActions), std::end(kActions), name); }

    // ---- into a script ----------------------------------------------------------------------------------------------
    namespace
    {
        struct Failure { std::string text; };
        [[noreturn]] void fail(const GraphNode& n, const std::string& what) { throw Failure{ std::format("Node {}: {}", n.id, what) }; }

        class Builder
        {
        public:
            Builder(const LogicGraph& g, Script& out) : m_g(g), m_out(out)
            {
                for (const GraphNode& n : g.nodes)
                {
                    if (std::none_of(std::begin(kKinds), std::end(kKinds), [&](const GraphKind& k) { return k.kind == n.kind; })) fail(n, std::format("there is no node '{}'", n.kind));
                    Pins& p = m_pins[n.id];
                    p.node = &n;
                    graphPins(n, p.in, p.out);
                }
                for (const GraphLink& l : g.links)
                {
                    const auto a = m_pins.find(l.from), b = m_pins.find(l.to);
                    if (a == m_pins.end() || b == m_pins.end()) throw Failure{ std::format("Node {}: a wire leads to node {}, which does not exist", a == m_pins.end() ? l.to : l.from, a == m_pins.end() ? l.from : l.to) };
                    const GraphPin *o = findPin(a->second.out, l.out), *i = findPin(b->second.in, l.in);
                    if (!o) fail(*a->second.node, std::format("it has no output '{}' any more", l.out));
                    if (!i) fail(*b->second.node, std::format("it has no input '{}' any more", l.in));
                    if ((o->type == PinType::Flow) != (i->type == PinType::Flow)) fail(*b->second.node, std::format("'{}' and '{}' do not fit", l.out, l.in));
                    if (o->type == PinType::Flow) { if (!m_next.emplace(std::pair{ l.from, l.out }, l.to).second) fail(*a->second.node, std::format("'{}' leads to two nodes: use a Sequence", l.out)); }
                    else if (!m_source.emplace(std::pair{ l.to, l.in }, std::pair{ l.from, l.out }).second) fail(*b->second.node, std::format("two wires end at '{}'", l.in));
                }
            }

            void run()
            {
                m_out.lenient    = false;
                m_out.graph      = true;
                m_out.properties = m_g.properties;
                for (const auto& [name, value] : m_g.variables)
                {
                    m_out.variables.push_back({ name, 0 });
                    if (value.isNull()) continue;
                    auto s = std::make_unique<Stmt>();
                    s->kind = Stmt::Kind::Var;
                    s->name = name;
                    s->line = 0;
                    s->expr = literal(value, 0);
                    m_out.setup.push_back(std::move(s));
                }
                for (const GraphNode& n : m_g.nodes)
                {
                    const bool isFunction = n.kind == "function";
                    if (!isFunction && n.kind != "start" && n.kind != "stop" && n.kind != "update" && n.kind != "message") continue;
                    if ((isFunction || n.kind == "message") && n.name.empty()) fail(n, "it needs a name");
                    Function f;
                    f.name       = isFunction || n.kind == "message" ? n.name : n.kind;
                    f.isEvent    = !isFunction;
                    f.isOverride = n.replaces;
                    f.line       = n.id;
                    f.params     = n.kind == "update" ? std::vector<std::string>{ "dt" } : n.params;
                    for (const Function& o : m_out.functions) if (o.name == f.name && o.isEvent == f.isEvent) fail(n, std::format("'{}' exists already in node {}", f.name, o.line));
                    // A value used after the block in which it was made needs its variable at the top: known only afterwards.
                    m_event = &n;
                    m_top.clear();
                    const usize watches = m_out.watches.size();
                    for (usize before = ~usize{ 0 }; before != m_top.size();)
                    {
                        before = m_top.size();
                        m_out.watches.resize(watches);
                        m_done.clear();
                        m_open.clear();
                        m_loops.clear();
                        m_statements = 0;
                        f.body = statement(Stmt::Kind::Block, n.id);
                        f.body->node = true;
                        m_open.emplace_back();
                        for (const u32 id : m_top)
                        {
                            StmtPtr v = statement(Stmt::Kind::Var, id);
                            v->name = resultOf(id);
                            f.body->block.push_back(std::move(v));
                        }
                        chain(next(n.id, "then"), {}, f.body->block);
                        m_open.pop_back();
                    }
                    m_out.functions.push_back(std::move(f));
                }
            }

        private:
            struct Pins { const GraphNode* node{ nullptr }; std::vector<GraphPin> in, out; };
            using Key = std::pair<u32, std::string>;

            static std::string resultOf(u32 id) { return std::format("_{}", id); }
            static ExprPtr expression(Expr::Kind kind, u32 line) { auto e = std::make_unique<Expr>(); e->kind = kind; e->line = line; return e; }
            static ExprPtr named(const std::string& name, u32 line) { ExprPtr e = expression(Expr::Kind::Name, line); e->name = name; return e; }
            StmtPtr statement(Stmt::Kind kind, u32 line) { auto s = std::make_unique<Stmt>(); s->kind = kind; s->line = line; return s; }

            static ExprPtr literal(const JsonValue& v, u32 line)
            {
                ExprPtr e = expression(Expr::Kind::Literal, line);
                if (v.isBool()) e->literal = Value(v.asBool());
                else if (v.isNumber()) e->literal = Value(v.asNumber());
                else if (v.isString()) e->literal = Value(v.asString());
                else if (v.isArray() && v.size() == 3) e->literal = Value(Vec3{ v[usize{ 0 }].asFloat(), v[usize{ 1 }].asFloat(), v[usize{ 2 }].asFloat() });
                else if (v.isArray()) { e->kind = Expr::Kind::List; for (const JsonValue& x : v.asArray()) e->args.push_back(literal(x, line)); }
                return e;
            }

            [[nodiscard]] u32 next(u32 id, const std::string& out) const { const auto it = m_next.find(Key{ id, out }); return it == m_next.end() ? 0 : it->second; }

            // ---- values ----
            // Null: an optional input nobody filled in.
            ExprPtr value(const GraphNode& n, const std::string& pin)
            {
                if (const auto w = m_source.find(Key{ n.id, pin }); w != m_source.end()) return source(*m_pins.at(w->second.first).node, w->second.second);
                if (const auto v = n.values.find(pin); v != n.values.end() && !v->second.isNull()) return literal(v->second, n.id);
                const GraphPin* p = findPin(m_pins.at(n.id).in, pin);
                if (p && !p->value.isNull()) return literal(p->value, n.id);
                if (p && p->optional) return nullptr;
                fail(n, std::format("'{}' needs a value", pin));
            }
            ExprPtr valueOrNil(const GraphNode& n, const std::string& pin) { ExprPtr e = value(n, pin); return e ? std::move(e) : literal({}, n.id); }

            ExprPtr watched(ExprPtr e, const GraphNode& n, const std::string& pin)
            {
                e->watch = static_cast<i32>(m_out.watches.size());
                for (usize i = 0; i < m_out.watches.size(); ++i) if (m_out.watches[i].node == n.id && m_out.watches[i].pin == pin) e->watch = static_cast<i32>(i);
                if (e->watch == static_cast<i32>(m_out.watches.size())) m_out.watches.push_back({ n.id, pin });
                return e;
            }

            // What an output gives, worked out where it is used.
            ExprPtr source(const GraphNode& n, const std::string& pin)
            {
                if (++m_depth > 100) fail(n, "the values run in a circle");
                ExprPtr e = watched(make(n, pin), n, pin);
                --m_depth;
                return e;
            }

            ExprPtr make(const GraphNode& n, const std::string& pin)
            {
                const std::string& k = n.kind;
                if (k == "message" || k == "function" || k == "update")
                {
                    if (&n != m_event) fail(n, std::format("'{}' is used in another event", pin));
                    return named(pin, n.id);
                }
                if (k == "foreach")
                {
                    if (std::find(m_loops.begin(), m_loops.end(), n.id) == m_loops.end()) fail(n, "the element only exists inside of the loop's body");
                    return named(resultOf(n.id), n.id);
                }
                if (k == "value") return valueOrNil(n, "value");
                if (k == "get")
                {
                    if (n.name.empty()) fail(n, "it needs a name");
                    if (const usize slash = n.name.find('/'); slash != std::string::npos)  // a part inside of a part
                    {
                        ExprPtr e = expression(Expr::Kind::Call, n.id);
                        e->name = "part";
                        e->args.push_back(literal(n.name, n.id));
                        return e;
                    }
                    return named(n.name, n.id);
                }
                if (k == "field") return field(n);
                if (k == "member" || k == "not" || k == "negate")
                {
                    ExprPtr e = expression(k == "member" ? Expr::Kind::Member : Expr::Kind::Unary, n.id);
                    if (k == "member") { e->name = n.name; e->lhs = value(n, "from"); return e; }
                    e->op  = k == "not" ? Tok::Bang : Tok::Minus;
                    e->rhs = value(n, "a");
                    return e;
                }
                if (k == "index") { ExprPtr e = expression(Expr::Kind::Index, n.id); e->lhs = value(n, "list"); e->rhs = value(n, "index"); return e; }
                if (k == "list")
                {
                    ExprPtr e = expression(Expr::Kind::List, n.id);
                    for (const GraphPin& p : m_pins.at(n.id).in) e->args.push_back(value(n, p.name));
                    return e;
                }
                if (k == "op")
                {
                    const auto op = std::find_if(std::begin(kOperators), std::end(kOperators), [&](const Operator& o) { return o.text == n.name; });
                    if (op == std::end(kOperators)) fail(n, std::format("there is no operator '{}'", n.name));
                    ExprPtr e = expression(Expr::Kind::Binary, n.id);
                    e->op  = op->tok;
                    e->lhs = value(n, "a");
                    e->rhs = value(n, "b");
                    return e;
                }
                if (k == "choose")
                {
                    ExprPtr e = expression(Expr::Kind::Choose, n.id);
                    e->cond = value(n, "if");
                    e->lhs  = value(n, "a");
                    e->rhs  = value(n, "b");
                    return e;
                }
                if (k == "expression")
                {
                    ExprPtr e;
                    std::string error;
                    if (!parseExpression(n.name, e, error)) fail(n, error);
                    std::set<std::string> inputs;
                    for (const GraphPin& p : m_pins.at(n.id).in) inputs.insert(p.name);
                    fill(e, n, inputs);
                    return e;
                }
                if (k == "call" && !findPin(m_pins.at(n.id).in, "do")) return call(n);
                if (k == "call" || k == "callOn" || k == "keep")
                {
                    if (!m_done.contains(n.id)) fail(n, "its result is used before it ran, or in another event");
                    const bool visible = std::any_of(m_open.begin(), m_open.end(), [&](const std::set<u32>& s) { return s.contains(n.id); });
                    if (!visible) m_top.insert(n.id);
                    return named(resultOf(n.id), n.id);
                }
                fail(n, std::format("it has no value '{}'", pin));
            }

            void fill(ExprPtr& e, const GraphNode& n, const std::set<std::string>& inputs)
            {
                if (!e) return;
                e->line = n.id;
                if (e->kind == Expr::Kind::Assign) fail(n, "an expression cannot change anything: use a Set node");
                if (e->kind == Expr::Kind::Name && inputs.contains(e->name)) { e = value(n, e->name); return; }
                fill(e->cond, n, inputs);
                fill(e->lhs, n, inputs);
                fill(e->rhs, n, inputs);
                for (ExprPtr& a : e->args) fill(a, n, inputs);
            }

            // entity.Component.field
            ExprPtr field(const GraphNode& n)
            {
                const usize dot = n.name.find('.');
                if (dot == std::string::npos || dot == 0 || dot + 1 >= n.name.size()) fail(n, "it needs a component and its field, like Light.intensity");
                ExprPtr e = named(n.name.substr(0, dot), n.id);
                if (ExprPtr entity = value(n, "entity")) { e->kind = Expr::Kind::Member; e->lhs = std::move(entity); }
                std::string rest = n.name.substr(dot + 1);  // position.x too
                for (;;)
                {
                    const usize more = rest.find('.');
                    ExprPtr m = expression(Expr::Kind::Member, n.id);
                    m->name = rest.substr(0, more);
                    m->lhs  = std::move(e);
                    e = std::move(m);
                    if (more == std::string::npos) return e;
                    rest = rest.substr(more + 1);
                }
            }

            ExprPtr call(const GraphNode& n)
            {
                if (n.name.empty()) fail(n, "it needs the name of a function");
                ExprPtr e = expression(n.kind == "callOn" ? Expr::Kind::CallMember : Expr::Kind::Call, n.id);
                e->name = n.name;
                ExprPtr entity;
                usize missing = 0;  // optional ones nobody filled in, before one that somebody did
                for (const GraphPin& p : m_pins.at(n.id).in)
                {
                    if (p.type == PinType::Flow) continue;
                    ExprPtr v = value(n, p.name);
                    if (p.name == "entity") { entity = std::move(v); continue; }
                    if (!v) { ++missing; continue; }
                    for (; missing; --missing) e->args.push_back(literal({}, n.id));
                    e->args.push_back(std::move(v));
                }
                if (entity) { e->kind = Expr::Kind::CallMember; e->lhs = std::move(entity); }
                return e;
            }

            // ---- flow ----
            [[nodiscard]] static bool ends(const GraphNode& n) { return n.kind == "return" || n.kind == "break" || n.kind == "continue"; }

            // The nodes every way from here comes through; nullopt: no way goes on (return, break, continue).
            using Through = std::optional<std::set<u32>>;
            const Through& through(u32 id)
            {
                const auto [it, fresh] = m_through.try_emplace(id);
                if (!fresh)
                {
                    if (m_inside.contains(id)) fail(*m_pins.at(id).node, "the flow runs in a circle: use a While, For Each or Every node");
                    return it->second;
                }
                const GraphNode& n = *m_pins.at(id).node;
                if (ends(n)) return it->second;
                m_inside.insert(id);
                Through all;
                bool first = true;
                const auto way = [&](const std::string& out) {
                    const u32 to = next(id, out);
                    const Through t = to ? through(to) : Through(std::set<u32>{});
                    if (!t) return;
                    if (first) { all = *t; first = false; return; }
                    std::erase_if(*all, [&](u32 x) { return !t->contains(x); });
                };
                if (n.kind == "branch") { way("true"); way("false"); }
                else if (n.kind == "while" || n.kind == "foreach") way("done");
                else if (n.kind == "sequence") way(m_pins.at(id).out.back().name);
                else way("then");
                if (all) all->insert(id);
                m_inside.erase(id);
                return m_through[id] = std::move(all);
            }

            // Where two ways meet again, 0 = nowhere.
            u32 meeting(u32 a, u32 b)
            {
                if (!a || !b) return 0;
                const Through x = through(a), y = through(b);
                if (!x || !y) return 0;
                u32 best = 0;
                usize most = 0;
                for (const u32 id : *x)
                    if (y->contains(id))
                        if (const Through& t = through(id); t && t->size() > most) { most = t->size(); best = id; }  // the earliest has the most behind it
                return best;
            }

            StmtPtr block(u32 first, std::set<u32> stops, u32 line)
            {
                StmtPtr s = statement(Stmt::Kind::Block, line);
                m_open.emplace_back();
                chain(first, stops, s->block);
                m_open.pop_back();
                return s;
            }

            void chain(u32 id, const std::set<u32>& stops, std::vector<StmtPtr>& out)
            {
                std::set<u32> seen;
                while (id && !stops.contains(id))
                {
                    const GraphNode& n = *m_pins.at(id).node;
                    if (!seen.insert(id).second) fail(n, "the flow runs in a circle: use a While, For Each or Every node");
                    if (++m_statements > kMaxStatements || m_open.size() > 100) fail(n, "the flow is too tangled, or runs in a circle");
                    const std::string& k = n.kind;
                    const auto put = [&](StmtPtr s) { s->node = true; out.push_back(std::move(s)); };
                    if (k == "branch")
                    {
                        const u32 yes = next(id, "true"), no = next(id, "false");
                        u32 after = meeting(yes, no);
                        StmtPtr s = statement(Stmt::Kind::If, id);
                        s->expr = value(n, "if");
                        std::set<u32> inner = stops;
                        const bool yesEnds = yes && !through(yes), noEnds = no && !through(no);
                        if (yesEnds && !noEnds) after = no;       // if (x) { return }  and on
                        else if (noEnds && !yesEnds) after = yes;
                        if (after) inner.insert(after);
                        s->body = block(yes, inner, id);
                        if (no && no != after && !inner.contains(no)) s->otherwise = block(no, inner, id);
                        put(std::move(s));
                        id = after;
                        continue;
                    }
                    if (k == "sequence")
                    {
                        const auto& outs = m_pins.at(id).out;
                        for (usize i = 0; i + 1 < outs.size(); ++i) if (const u32 to = next(id, outs[i].name)) put(block(to, {}, id));
                        id = next(id, outs.back().name);
                        continue;
                    }
                    if (k == "choice")
                    {
                        std::vector<Answer> answers;
                        for (i32 i = 1; findPin(m_pins.at(id).out, std::to_string(i)); ++i)
                            answers.push_back({ value(n, std::format("answer {}", i)), value(n, std::format("if {}", i)), block(next(id, std::to_string(i)), {}, id) });
                        put(choiceStatement(id, value(n, "speaker"), value(n, "question"), std::move(answers)));
                        id = next(id, "then");
                        continue;
                    }
                    if (k == "while" || k == "foreach")
                    {
                        const bool each = k == "foreach";
                        StmtPtr s = statement(each ? Stmt::Kind::ForIn : Stmt::Kind::While, id);
                        s->expr = value(n, each ? "in" : "while");
                        s->name = resultOf(id);
                        m_loops.push_back(id);
                        s->body = block(next(id, "body"), {}, id);
                        m_loops.pop_back();
                        put(std::move(s));
                        id = next(id, "done");
                        continue;
                    }
                    if (k == "after" || k == "every")
                    {
                        StmtPtr s = statement(k == "after" ? Stmt::Kind::After : Stmt::Kind::Every, id);
                        s->expr = value(n, "seconds");
                        s->body = block(next(id, k == "after" ? "later" : "body"), {}, id);
                        put(std::move(s));
                        id = next(id, "then");
                        continue;
                    }
                    if (k == "return")
                    {
                        StmtPtr s = statement(Stmt::Kind::Return, id);
                        s->expr = value(n, "value");
                        put(std::move(s));
                        return;
                    }
                    if (k == "break" || k == "continue") { put(statement(k == "break" ? Stmt::Kind::Break : Stmt::Kind::Continue, id)); return; }
                    if (k == "wait" || k == "waitFrame" || k == "waitUntil")
                    {
                        StmtPtr s = statement(k == "waitUntil" ? Stmt::Kind::WaitUntil : Stmt::Kind::Wait, id);
                        if (k != "waitFrame") s->expr = value(n, k == "wait" ? "seconds" : "until");
                        put(std::move(s));
                    }
                    else if (k == "say") put(sayStatement(id, value(n, "speaker"), value(n, "text"), value(n, "voice"), value(n, "seconds")));
                    else if (k == "send")
                    {
                        if (n.name.empty()) fail(n, "the message needs a name");
                        StmtPtr s = statement(Stmt::Kind::Send, id);
                        s->name   = n.name;
                        s->target = value(n, "to");
                        for (const std::string& p : n.params) s->args.push_back(value(n, p));
                        s->expr = value(n, "after");
                        put(std::move(s));
                    }
                    else if (k == "super")
                    {
                        StmtPtr s = statement(Stmt::Kind::Expr, id);
                        s->expr = expression(Expr::Kind::CallSuper, id);
                        for (const std::string& p : n.params) s->expr->args.push_back(value(n, p));
                        put(std::move(s));
                    }
                    else if (k == "set" || k == "setField" || k == "setMember" || k == "setIndex")
                    {
                        const std::string_view how = n.params.empty() || k == "setIndex" ? std::string_view("=") : std::string_view(n.params[0]);
                        const auto op = std::find_if(std::begin(kAssignments), std::end(kAssignments), [&](const Operator& o) { return o.text == how; });
                        if (op == std::end(kAssignments)) fail(n, std::format("there is no '{}'", how));
                        if (n.name.empty() && k != "setIndex") fail(n, "it needs a name");
                        ExprPtr e = expression(Expr::Kind::Assign, id);
                        e->op = op->tok;
                        if (k == "set") e->lhs = named(n.name, id);
                        else if (k == "setField") e->lhs = field(n);
                        else if (k == "setMember") { e->lhs = expression(Expr::Kind::Member, id); e->lhs->name = n.name; e->lhs->lhs = value(n, "entity"); }
                        else { e->lhs = expression(Expr::Kind::Index, id); e->lhs->lhs = value(n, "list"); e->lhs->rhs = value(n, "index"); }
                        e->rhs = value(n, "value");
                        StmtPtr s = statement(Stmt::Kind::Expr, id);
                        s->expr = std::move(e);
                        put(std::move(s));
                    }
                    else if (k == "call" || k == "callOn" || k == "keep")
                    {
                        ExprPtr e = k == "keep" ? value(n, "value") : call(n);
                        const bool used = std::any_of(m_g.links.begin(), m_g.links.end(), [&](const GraphLink& l) { return l.from == id && l.out == (k == "keep" ? "value" : "result"); });
                        StmtPtr s = statement(used && !m_top.contains(id) ? Stmt::Kind::Var : Stmt::Kind::Expr, id);
                        s->name = resultOf(id);
                        if (used && m_top.contains(id))
                        {
                            s->expr = expression(Expr::Kind::Assign, id);
                            s->expr->op  = Tok::Assign;
                            s->expr->lhs = named(resultOf(id), id);
                            s->expr->rhs = std::move(e);
                        }
                        else s->expr = std::move(e);
                        put(std::move(s));
                        m_done.insert(id);
                        if (used) (m_top.contains(id) ? m_open.front() : m_open.back()).insert(id);
                    }
                    else fail(n, "this node has no place in the flow");
                    id = next(id, "then");
                }
            }

            const LogicGraph& m_g;
            Script& m_out;
            std::unordered_map<u32, Pins> m_pins;
            std::map<Key, u32> m_next;
            std::map<Key, Key> m_source;
            std::unordered_map<u32, Through> m_through;
            std::set<u32> m_inside, m_top, m_done;
            std::vector<std::set<u32>> m_open;  // blocks around, with the results made in them
            std::vector<u32> m_loops;
            const GraphNode* m_event{ nullptr };
            u32 m_depth{ 0 };
            usize m_statements{ 0 };
        };
    }

    bool graphToScript(const LogicGraph& graph, Script& out, std::string& error)
    {
        try { Builder(graph, out).run(); }
        catch (const Failure& f) { error = f.text; return false; }
        return true;
    }

    ScriptDebugger& scriptDebugger() { static ScriptDebugger s; return s; }
}
