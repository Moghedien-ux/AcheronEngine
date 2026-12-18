#pragma once

#include <Acheron/Core/Types.h>
#include <Acheron/Math/Math.h>
#include <string>
#include <unordered_map>
#include <vector>

namespace acheron
{
    class Scene;

    struct SaveGameData
    {
        std::string sceneName;
        Vec3 playerPosition{ 0.0f };
        f32  playerYaw{ 0.0f };
        f32  hp{ 100.0f };
        f32  maxHp{ 100.0f };
        f32  stamina{ 100.0f };
        i32  score{ 0 };
        std::unordered_map<std::string, i32> inventory;
        std::vector<std::string> usedInteractables;
        std::vector<std::string> triggeredVolumes;
        std::vector<std::string> openedDoors;
    };

    class SaveGameManager final
    {
    public:
        static Result<SaveGameData> captureFromScene(const Scene& scene, i32 currentScore = 0);
        static Result<void> applyToScene(const SaveGameData& data, Scene& scene, i32* outScore = nullptr);

        static Result<void> saveToFile(const std::string& path, const Scene& scene, i32 currentScore = 0);
        static Result<SaveGameData> loadFromFile(const std::string& path, Scene& scene, i32* outScore = nullptr);
    };
}
