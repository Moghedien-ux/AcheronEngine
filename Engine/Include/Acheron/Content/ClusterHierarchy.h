#pragma once
// =====================================================================================
// Cluster hierarchy (T10.2): the offline build of a cluster DAG.
//
//  Level 0 splits the mesh into clusters (<= 64 vertices, <= 124 triangles, like the GPU
//  meshlets). Each level then
//    1. partitions the clusters into groups of up to 32 by the borders they share
//       (multilevel graph bisection: heavy-edge coarsening, greedy graph growing,
//       Fiduccia-Mattheyses refinement; written from Karypis & Kumar 1998),
//    2. simplifies every group to half its triangles with the QEM simplifier while its
//       border with the other groups stays locked,
//    3. splits the result into new clusters, which form the next level,
//  until one cluster is left (or simplification stalls: those clusters become roots).
//
//  Every cluster carries two LOD tests, as in Karis, Stubbe, Wihlidal
//  (SIGGRAPH 2021 Advances): its own (lodSphere / lodError, from the group that made it)
//  and its parent's (the sphere / error of the group it is simplified in). A view renders
//  a cluster when its own projected error is small enough and its parent's is not. Errors
//  grow and spheres nest from level to level, so the choice is the same for all clusters
//  of a group and the cut has no cracks.
// =====================================================================================

#include <Acheron/Math/Math.h>
#include <string>
#include <vector>

namespace acheron::content
{
    inline constexpr u32 kClusterMaxVertices  = 64;
    inline constexpr u32 kClusterMaxTriangles = 124;
    inline constexpr u32 kClusterMaxGroup     = 32;  // clusters per group
    inline constexpr u32 kClusterNone         = 0xFFFFFFFFu;

    struct HierarchyCluster
    {
        u32 vertexOffset{ 0 }, triangleOffset{ 0 };  // into ClusterHierarchy::vertices / triangles
        u32 vertexCount{ 0 }, triangleCount{ 0 };
        Vec4 sphere{};                                // culling bounds, mesh space
        Vec4 cone{};                                  // normal cone axis + sin cutoff (> 1 = never cull), as Meshlet
        Vec4 lodSphere{};                             // bounds of the group that made it (level 0: its own sphere)
        f32 lodError{ 0.0f };                         // deviation from the source mesh, mesh units (level 0: 0)
        u32 group{ kClusterNone };                    // the group it is simplified in (none = root)
        u32 generatingGroup{ kClusterNone };          // the group whose simplification made it (none = level 0)
        u32 level{ 0 };
    };
    static_assert(sizeof(HierarchyCluster) == 80);

    struct ClusterGroup
    {
        Vec4 lodSphere{};                             // encloses the lodSphere of every member
        f32 error{ 0.0f };                            // >= every member's lodError; lodError of what it made
        u32 level{ 0 };                               // level of its members
        u32 firstMember{ 0 }, memberCount{ 0 };       // into ClusterHierarchy::groupMembers
        u32 firstGenerated{ 0 }, generatedCount{ 0 }; // the clusters it made (contiguous)
        u32 pad[2]{};
    };
    static_assert(sizeof(ClusterGroup) == 48);

    struct ClusterHierarchy
    {
        std::vector<HierarchyCluster> clusters;  // level 0 first, then level by level
        std::vector<ClusterGroup> groups;
        std::vector<u32> groupMembers;           // cluster indices
        std::vector<u32> vertices;               // mesh vertex index per cluster vertex
        std::vector<u32> triangles;              // 3 x u8 cluster-local indices per u32
        u32 levelCount{ 0 };
        u32 sourceTriangles{ 0 };

        [[nodiscard]] bool empty() const noexcept { return clusters.empty(); }
    };

    struct ClusterBuildStats
    {
        f64 totalMs{ 0 }, clusterMs{ 0 }, partitionMs{ 0 }, simplifyMs{ 0 };
        u32 levels{ 0 }, clusters{ 0 }, groups{ 0 }, roots{ 0 }, rootTriangles{ 0 }, stalledGroups{ 0 };
        u32 threads{ 0 };
        std::vector<u32> trianglesPerLevel, clustersPerLevel;
    };

    // A vertex the coarser levels of a leaf mesh add: `source` moved to another place (T16.7).
    struct ClusterExtraVertex
    {
        u32 source;
        Vec3 position;
    };

    // Builds the hierarchy of a triangle list. `threads` = 0: all hardware threads.
    // With `leaves` the mesh is foliage: many small separate pieces. Edge collapses would shrink those to nothing and leave bare
    // branches in the distance, so a coarser level keeps the total area instead: fewer leaves, each a bit larger. The larger ones
    // need vertices of their own; they get the numbers after the source vertices, in the order of `leaves`.
    bool buildClusterHierarchy(const std::vector<Vec3>& positions, const std::vector<u32>& indices, ClusterHierarchy& out,
                               ClusterBuildStats* stats = nullptr, u32 threads = 0, std::vector<ClusterExtraVertex>* leaves = nullptr);

    struct ClusterValidation
    {
        bool ok{ false };
        std::string message;                // first problem found, or a summary
        u32 errorViolations{ 0 };           // a member error above its group's
        u32 sphereViolations{ 0 };          // a member sphere outside its group's
        u32 structureViolations{ 0 };       // membership / level / range problems
        u32 levelsChecked{ 0 }, cutsChecked{ 0 };
        u64 sourceOpenEdges{ 0 };           // border edges of the source mesh
        u64 maxCrackEdges{ 0 };             // open edges not on the source border, worst cut
        u64 maxDuplicateEdges{ 0 };         // directed edges used twice, worst cut (overlap), above the source's
    };

    // Checks monotonic errors, nested spheres and the structure, and counts cracks (open edges
    // that are not on the source mesh's border) at every fixed level and at view-dependent cuts.
    // `residencies` (T10.5): also checks view cuts limited to these sets of resident groups.
    ClusterValidation validateClusterHierarchy(const ClusterHierarchy& h, const std::vector<Vec3>& positions,
                                               const std::vector<u32>& sourceIndices, const std::vector<std::vector<u8>>* residencies = nullptr);

    // Clusters that show level `level`: that level, plus roots of lower levels.
    void selectClusterLevel(const ClusterHierarchy& h, u32 level, std::vector<u32>& outClusters);
    // Clusters a view at `eye` renders for a maximum projected error `threshold`
    // (error / distance to the sphere, in mesh units per unit distance).
    // With `groupResident` (T10.5), a group that is not resident is not refined: the clusters made from it stand in.
    void selectClusterCut(const ClusterHierarchy& h, const Vec3& eye, f32 threshold, std::vector<u32>& outClusters,
                          const std::vector<u8>* groupResident = nullptr);
    // Triangle list (mesh vertex indices) of a set of clusters.
    void gatherClusterTriangles(const ClusterHierarchy& h, const std::vector<u32>& clusters, std::vector<u32>& outIndices);
}
