#pragma once

#include <Acheron/Assets/Material.h>
#include <Acheron/Assets/Mesh.h>
#include <memory>
#include <string>
#include <vector>

namespace acheron
{
    class AssetManager;

    struct ObjImportResult
    {
        MeshHandle mesh{};
        MaterialHandle primaryMaterial{};
        std::string meshName;
        std::string primaryMaterialName;
        std::vector<std::string> materialNames;
    };

    class ObjLoader final
    {
    public:
        static Result<std::unique_ptr<Mesh>> loadFromFile(const std::string& filePath);
        static Result<std::unique_ptr<Mesh>> loadFromString(const std::string& objSource, const std::string& meshName);
        static Result<ObjImportResult> importFile(const std::string& filePath, AssetManager& assets);
    };
}
