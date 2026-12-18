#pragma once

#include <Acheron/Animation/Animation.h>
#include <Acheron/Core/Types.h>
#include <string>
#include <vector>

namespace acheron
{
    class AssetManager;

    struct GltfImportedMesh
    {
        std::string name;
        MeshHandle mesh{};
        MaterialHandle material{};
        std::string meshName;
        std::string materialName;
        SkeletonHandle skeleton{};
        std::string skeletonName;
        std::string defaultClipName;
    };

    struct GltfImportResult
    {
        std::string assetName;
        std::vector<GltfImportedMesh> meshes;
        std::vector<std::string> animationClipNames;
        SkeletonHandle skeleton{};
        std::string skeletonName;
        std::string defaultClipName;
    };

    // Native zero-dependency glTF 2.0 / GLB importer (Meshes, PBR Materials, Embedded WIC Textures, Skins & Animations)
    class GltfLoader final
    {
    public:
        static Result<GltfImportResult> importFile(const std::string& filePath, AssetManager& assets);
    };
}
