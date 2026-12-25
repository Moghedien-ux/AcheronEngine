#pragma once
// The visual form of AcheronScript (T21.4): a file of nodes (.achgraph) that becomes the same syntax tree as text, and so the
// same bytecode. Everything that takes a script takes a graph: classes, inheritance, reloading, packages.
#include <Acheron/Core/Json.h>
#include <Acheron/ECS/Entity.h>
#include <Acheron/Math/Math.h>
#include <functional>
#include <map>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace acheron::content { class AssetDatabase; }

namespace acheron::script
{
    struct Script;

    enum class PinType : u8 { Flow, Any, Number, Bool, Vec3, Text, Entity, List };

    struct GraphPin
    {
        std::string name;
        PinType type{ PinType::Any };
        bool optional{ false };
        JsonValue value;  // of an input without a wire, until the node has its own
    };

    struct GraphNode
    {
        u32 id{ 0 };
        std::string kind;  // see graphKinds()
        std::string name;  // what it is about: a message, function, variable, "Component.field", an operator, an expression
        Vec2 pos{};
        std::vector<std::string> params;         // names of the values of an event, function, message; an operator like "+=" of a set
        std::map<std::string, JsonValue> values; // by input: used while no wire ends there
        bool replaces{ false };                  // an event: instead of that of the parent class
    };

    struct GraphLink
    {
        u32 from{ 0 };
        std::string out;
        u32 to{ 0 };
        std::string in;
        bool operator==(const GraphLink&) const = default;
    };

    struct LogicGraph
    {
        std::vector<GraphNode> nodes;
        std::vector<GraphLink> links;
        JsonValue::Array properties;                     // as in a class file
        std::vector<std::pair<std::string, JsonValue>> variables;  // with their starting values
        u32 nextId{ 1 };

        [[nodiscard]] GraphNode* node(u32 id);
        [[nodiscard]] const GraphNode* node(u32 id) const;
        // Wires that end at pins a node no longer has.
        void dropLooseLinks();
        // Joins two pins; a flow output and a value input keep only the newest wire. False when they do not fit.
        bool connect(u32 from, const std::string& out, u32 to, const std::string& in);
        void erase(u32 id);
    };

    struct GraphKind { std::string_view kind, title, group, help; };
    [[nodiscard]] std::span<const GraphKind> graphKinds();

    void graphPins(const GraphNode& node, std::vector<GraphPin>& inputs, std::vector<GraphPin>& outputs);
    [[nodiscard]] std::string graphTitle(const GraphNode& node);

    struct ScriptFunction { std::string_view name, help; bool action; };  // action: does something, so it needs its place in the flow
    [[nodiscard]] std::vector<ScriptFunction> scriptFunctions();

    inline constexpr std::string_view kGraphExtension = ".achgraph";
    [[nodiscard]] bool isGraphSource(std::string_view source);
    bool readGraph(const std::string& source, LogicGraph& out, std::string& error);
    [[nodiscard]] std::string writeGraph(const LogicGraph& graph);
    [[nodiscard]] std::string graphTemplate(const std::string& className);

    // False with "Node n: ..." in `error`.
    bool graphToScript(const LogicGraph& graph, Script& out, std::string& error);

    // ---- looking at a running graph ----
    // Only programs compiled while `graphs` is on can be watched and stopped; games leave it off and pay nothing.
    struct ScriptDebugger
    {
        struct Stop { ecs::EntityId entity; std::string path; u32 node{ 0 }; bool suspended{ false }; };

        bool graphs{ false };
        std::set<std::pair<std::string, u32>, std::less<>> breakpoints;  // path of the graph, node
        bool step{ false };          // stop at the next node of stepIn
        ecs::EntityId stepIn{ ecs::kNullEntity };
        std::vector<Stop> stops;     // the program that drives the runtime pauses while there are any
        [[nodiscard]] bool active() const noexcept { return step || !breakpoints.empty(); }
    };
    [[nodiscard]] ScriptDebugger& scriptDebugger();

    void checkGraphs(content::AssetDatabase& assets, const std::function<void(bool, const char*)>& check);
}
