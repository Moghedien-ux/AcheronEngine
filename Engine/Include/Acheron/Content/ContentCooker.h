#pragma once

#include <Acheron/Assets/AssetManager.h>
#include <Acheron/Core/Types.h>
#include <Acheron/Scene/Scene.h>
#include <string>
#include <vector>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — Content Cooker (capstone)
    //
    // Runs the offline content pipeline over a Scene in one pass:
    //   * Virtual-geometry LOD chain + spatial cluster decomposition per mesh.
    //   * Aggregated triangle/cluster budget report for the cook log.
    //
    // This is the single entry point an editor "Cook Content" command or a
    // headless build step calls to turn authored scene meshes into the
    // GPU-driven render representation consumed at runtime.
    // ---------------------------------------------------------------------------

    struct MeshCookReport
    {
        std::string name;
        u32  sourceTriangles{ 0 };
        u32  lodTriangles{ 0 };
        u32  clusterCount{ 0 };
        f32  normalizedLodError{ 0.0f };
    };

    struct ContentCookOptions
    {
        f32 lodRatio{ 0.5f };            // fraction of source triangles kept in the cooked LOD
        u32 clusterTriangleBudget{ 128 };// triangles per virtual-geometry cluster
        bool buildClusters{ true };
    };

    struct ContentCookReport
    {
        std::vector<MeshCookReport> meshes;
        u32  totalSourceTriangles{ 0 };
        u32  totalLodTriangles{ 0 };
        u32  totalClusters{ 0 };
        f64  cookSeconds{ 0.0 };
        bool ok{ false };
    };

    class ContentCooker final
    {
    public:
        static ContentCookReport cookScene(
            const Scene&               scene,
            const AssetManager&        assets,
            const ContentCookOptions&  options = {});
    };
}