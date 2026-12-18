#pragma once

#include <Acheron/Assets/UsdMeshLoader.h>
#include <Acheron/Core/Types.h>
#include <string>
#include <string_view>
#include <vector>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — USD Scene Loader
    //
    // Reads a .usda scene containing multiple `def Mesh` prims into named mesh
    // data, the DCC scene-graph entry point for the cook pipeline.
    // ---------------------------------------------------------------------------

    struct UsdSceneMesh
    {
        std::string name;
        UsdMeshData data;
    };

    struct UsdScene
    {
        std::vector<UsdSceneMesh> meshes;
    };

    class UsdSceneLoader final
    {
    public:
        static bool loadFromMemory(std::string_view text, UsdScene& out, std::string& error);
        static bool loadFromFile(const std::string& path, UsdScene& out, std::string& error);
    };
}