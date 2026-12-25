#pragma once

#include <Acheron/Assets/Mesh.h>
#include <memory>
#include <string>

namespace acheron
{
    class ObjLoader final
    {
    public:
        static Result<std::unique_ptr<Mesh>> loadFromFile(const std::string& filePath);
        static Result<std::unique_ptr<Mesh>> loadFromString(const std::string& objSource, const std::string& meshName);
    };
}
