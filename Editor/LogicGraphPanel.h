#pragma once
// What the Logic Graph tab (T21.4) shows and remembers. The panel itself: LogicGraphPanel.cpp.
#include <Acheron/Script/LogicGraph.h>
#include <Acheron/Script/ScriptLogic.h>
#include <deque>
#include <set>
#include <string>
#include <vector>

namespace acheron::editor
{
    struct LogicGraphView
    {
        std::string path;    // of the open graph; empty = none
        script::LogicGraph graph;
        std::string text;    // the graph as text; every edit makes a new one
        std::string inUse;   // the last text without mistakes: what the game runs
        std::string onDisk;
        std::deque<std::string> undo, redo;
        std::string error;
        u32 errorNode{ 0 };

        Vec2 pan{};
        f32 zoom{ 1.0f };
        bool large{ false };   // the graph has the window; the game and the inspector are right of it
        u32 fit{ 2 };          // frames in which everything is framed: the canvas may just have changed its size
        std::set<u32> selected;
        enum class Drag : u8 { None, Nodes, Wire, Box, Pan } drag{ Drag::None };
        Vec2 dragStart{}, moved{};
        u32 wireNode{ 0 };     // where a dragged wire starts
        std::string wirePin;
        bool wireOut{ false };
        bool hasKeys{ false }; // the last click went into the canvas: shortcuts are for the graph

        struct Choice { std::string label, group, help; script::GraphNode node; };
        std::vector<Choice> choices;  // of the open popup
        std::string search;
        Vec2 addAt{};
        bool addWire{ false };        // the new node goes to the end of the dragged wire
        bool focusSearch{ false };
        i32 highlighted{ 0 };

        std::vector<script::GraphNode> copiedNodes;
        std::vector<script::GraphLink> copiedLinks;

        ecs::EntityId watched{ ecs::kNullEntity };
        u32 shownStop{ 0 };
        script::GraphTrace trace;
        bool tracing{ false };
    };
}
