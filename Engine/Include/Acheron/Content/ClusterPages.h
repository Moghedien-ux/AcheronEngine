#pragma once
// =====================================================================================
// Cluster pages (T10.5): the streaming layout of a cluster hierarchy (T10.2).
//
//  The geometry of a hierarchy is cut into fixed 128 KiB pages. The unit is the group: its
//  member clusters are what a view needs when it refines the clusters made from the group.
//  Groups are written coarse to fine (the roots first), children near their parents, and
//  packed without holes, so a group lies in one page or in two consecutive ones.
//
//  A cluster stores its vertices (48 B each, as in the vertex pool) and then its packed
//  triangles, addressed by dword offsets inside its page.
//
//  Dependencies: a group may only be used while every group that its simplification led to
//  is there too. Each page lists the pages of those parent groups; they always come earlier
//  in the file. Any set of pages that contains the dependencies of its members gives a cut
//  without cracks or overlaps (Phase10.md).
//
//  The proxy is a coarse, crack-free version of the whole mesh (at most ~16k triangles). It
//  stays in the ordinary vertex / index pools for everything that isn't drawn through the
//  hierarchy: ray tracing, the forward path, cascades, picking bounds.
// =====================================================================================

#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Content/ClusterHierarchy.h>

namespace acheron::content
{
    inline constexpr u32 kClusterPageBytes      = 128u * 1024u;
    inline constexpr u32 kClusterPageDwordBits  = 15;                    // dword offsets inside a page
    inline constexpr u32 kClusterPageSpan       = 0x80000000u;           // group page code: also uses the next page
    inline constexpr u32 kClusterMaxPages       = 65535;                 // page index bits in a streamed Meshlet (16)
    inline constexpr u32 kClusterProxyTriangles = 16384;

    struct ClusterPage
    {
        Vec4 sphere{};                                 // bounds of the page's groups, mesh space
        f32 maxError{ 0.0f };                          // largest error of a group in the page
        u32 firstDependency{ 0 }, dependencyCount{ 0 };
        u32 usedBytes{ 0 };
    };
    static_assert(sizeof(ClusterPage) == 32);

    struct ClusterPageSet
    {
        MeshData proxy;
        AABB bounds{};                    // of the full mesh
        Vec4 sphere{};
        u32 sourceVertices{ 0 };
        ClusterHierarchy hierarchy;       // no vertices / triangles: the cluster offsets are dwords inside its page
        std::vector<u32> clusterPages;    // page of each cluster
        std::vector<u32> groupPages;      // page code of each group's members (page, | kClusterPageSpan)
        std::vector<ClusterPage> pages;
        std::vector<u32> dependencies;    // page indices, always lower than the page that lists them
        u32 rootPages{ 0 };               // pages [0, rootPages) hold the roots and stay resident
    };

    // `pageData` receives pages.size() x 128 KiB.
    bool buildClusterPages(const MeshData& mesh, const ClusterHierarchy& h, ClusterPageSet& out, std::vector<u8>& pageData,
                           u32 proxyTriangles = kClusterProxyTriangles);

    // Compares every cluster in the pages with the source, and checks the dependencies; then closes random page sets
    // over them and counts cracks in the cuts they allow. False (and `message`) on the first problem.
    bool validateClusterPages(const MeshData& mesh, const ClusterHierarchy& h, const ClusterPageSet& set, const std::vector<u8>& pageData,
                              std::string& message);

    // Group residency for selectClusterCut from page residency.
    void groupResidency(const ClusterPageSet& set, const std::vector<u8>& pageResident, std::vector<u8>& outGroups);
}
