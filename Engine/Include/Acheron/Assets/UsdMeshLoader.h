#pragma once

#include <Acheron/Core/Types.h>
#include <Acheron/Math/Math.h>
#include <string>
#include <string_view>
#include <vector>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — USD Mesh Importer (DCC interchange)
    //
    // Minimal ASCII USD (.usda) `def Mesh` reader: extracts points,
    // faceVertexIndices and faceVertexCounts so DCC-authored geometry (Maya /
    // Houdini / Blender -> USD) can enter the cook pipeline.
    // ---------------------------------------------------------------------------

    struct UsdMeshData
    {
        std::vector<Vec3> points;
        std::vector<u32> faceVertexIndices;
        std::vector<u32> faceVertexCounts;
    };

    class UsdMeshLoader final
    {
    public:
        static bool loadFromMemory(std::string_view text, UsdMeshData& out, std::string& error);
        static bool loadFromFile(const std::string& path, UsdMeshData& out, std::string& error);
    };
}