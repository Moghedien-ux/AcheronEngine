#pragma once
// What the Animation Graph tab (T22.4) shows and remembers. Implementation: AnimGraphPanel.cpp.

#include "GraphCanvas.h"
#include <Acheron/Anim/AnimGraphAsset.h>
#include <set>
#include <string>
#include <vector>

namespace acheron::editor
{
    struct AnimGraphView
    {
        std::string path;    // open .achanimgraph path; empty = none
        u64 assetId{ 0 };
        anim::AnimGraphDoc doc;
        GraphUndoStack history;
        std::string error;

        GraphCanvasNav nav;
        usize activeLayer{ 0 };
        i32 sideTab{ 0 };    // 0 = Inspector, 1 = Layers, 2 = Params

        std::set<u32> selectedStates;
        u32 selectedTransition{ 0 };

        // Blend space sub-view (double-click a Blend1D or Blend2D state)
        u32 editingBlendState{ 0 };
        i32 selectedSample{ -1 };
        bool draggingSample{ false };

        enum class Drag : u8 { None, Nodes, Transition, Box, Pan } drag{ Drag::None };
        Vec2 dragStart{}, moved{};
        std::string transFromState;  // "" or "*" = Any State

        // Search / Add popup
        std::string search;
        Vec2 addAt{};
        bool focusSearch{ false };
        i32 highlighted{ 0 };

        // Copy/paste buffer
        std::vector<anim::AnimGraphStateDef> copiedStates;
        std::vector<anim::AnimGraphTransitionDef> copiedTransitions;

        // Live character watch
        ecs::EntityId watchedEntity{ ecs::kNullEntity };
        std::string newParamName{ "param" };
        i32 newParamType{ 0 };
        std::string newLayerName{ "Layer" };
    };
}
