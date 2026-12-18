#include <Acheron/Content/ContentCooker.h>
#include <Acheron/Content/MeshOptimizer.h>

#include <chrono>
#include <unordered_set>

namespace acheron
{
    ContentCookReport ContentCooker::cookScene(
        const Scene&              scene,
        const AssetManager&       assets,
        const ContentCookOptions& options)
    {
        ContentCookReport report;
        const auto t0 = std::chrono::steady_clock::now();

        // Collect the unique meshes referenced by the scene's renderers.
        std::vector<MeshHandle> handles;
        std::unordered_set<u32> seen;
        scene.registry().each<ecs::MeshRendererComponent>(
            [&](ecs::EntityId, const ecs::MeshRendererComponent& mr) {
                if (!mr.mesh.isValid()) return;
                if (seen.insert(mr.mesh.index).second)
                    handles.push_back(mr.mesh);
            });

        const f32 ratio = std::clamp(options.lodRatio, 0.05f, 1.0f);
        report.meshes.reserve(handles.size());

        for (const MeshHandle h : handles)
        {
            const Mesh* mesh = assets.getMesh(h);
            if (!mesh) continue;

            MeshCookReport mr;
            mr.name = mesh->name();
            mr.sourceTriangles = mesh->indexCount() / 3;

            MeshLodOptions lodOpt{};
            lodOpt.targetTriangleRatio = ratio;
            const SimplifiedMesh lod = MeshOptimizer::simplifyMesh(*mesh, lodOpt);
            mr.lodTriangles = static_cast<u32>(lod.indices.size() / 3);
            mr.normalizedLodError = lod.normalizedError;

            if (options.buildClusters)
            {
                const MeshClusterSet clusters =
                    MeshOptimizer::buildClustersForMesh(*mesh, options.clusterTriangleBudget);
                mr.clusterCount = static_cast<u32>(clusters.clusters.size());
            }

            report.totalSourceTriangles += mr.sourceTriangles;
            report.totalLodTriangles    += mr.lodTriangles;
            report.totalClusters        += mr.clusterCount;
            report.meshes.push_back(std::move(mr));
        }

        const auto t1 = std::chrono::steady_clock::now();
        report.cookSeconds = std::chrono::duration<f64>(t1 - t0).count();
        report.ok = !report.meshes.empty();
        return report;
    }
}