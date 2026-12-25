#pragma once
// =====================================================================================
// GamePackager — exports a self-contained standalone game directory with cooked
// Data/game.achpak, game.json manifest, standalone AcheronPlayer executable, HLSL
// shaders, and DXC/Agility runtime DLLs.
// =====================================================================================

#include <Acheron/Content/AssetCooker.h>
#include <string>

namespace acheron::gfx { class PipelineCache; }

namespace acheron::content
{
    struct PackageOptions
    {
        std::string outputDir;
        std::string gameName{ "AcheronGame" };
        u32 windowWidth{ 1600 };
        u32 windowHeight{ 900 };
        bool fullscreen{ false };
        bool clusterHierarchies{ true };  // cook cluster DAGs into the .achmesh entries
        bool clusterStreaming{ true };    // store large hierarchies in streaming pages
        bool pakTextures{ true };
        bool compress{ true };            // compressed pak
        std::vector<CookOptions::Level> levels;  // see CookOptions
        std::string startLevel, project;
        // Not a whole game but a part for the one in this folder, which was given out: outputDir gets only what a player puts into it.
        std::string partFor;
        bool addOn{ false };              // otherwise a patch
        std::string partName;             // of the add-on, as players see it
        gfx::PipelineCache* pipelines{ nullptr };  // ship compiled shaders, so that the first start compiles nothing
    };

    struct PackageResult
    {
        bool ok{ false };
        std::string error;
        std::string executablePath;
        std::string pakPath;
        u64 totalBytes{ 0 };
        CookStats cookStats{};
        PartStats part{};
    };

    [[nodiscard]] PackageResult packageStandaloneGame(const world::Scene& scene, AssetDatabase& assets,
                                                      const PackageOptions& options);
}
