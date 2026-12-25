#pragma once

#include <Acheron/Scene/Scene.h>
#include <string>

namespace acheron
{
    class SceneSerializer final
    {
    public:
        static std::string serializeToString(const Scene& scene, const AssetManager& assets);
        static Result<void> deserializeFromString(const std::string& text, Scene& outScene, AssetManager& assets);

        static Result<void> saveToFile(const Scene& scene, const AssetManager& assets, const std::string& filePath);
        static Result<void> loadFromFile(const std::string& filePath, Scene& outScene, AssetManager& assets);
    };
}
