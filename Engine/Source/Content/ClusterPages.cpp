#include <Acheron/Content/ClusterPages.h>
#include <algorithm>
#include <cstring>
#include <format>

namespace acheron::content
{
    namespace
    {
        Vec4 mergeSpheres(const Vec4& a, const Vec4& b)
        {
            if (a.w < 0.0f) return b;
            const Vec3 d = b.xyz() - a.xyz();
            const f32 dist = d.length();
            if (dist + b.w <= a.w) return a;
            if (dist + a.w <= b.w) return b;
            const f32 r = 0.5f * (dist + a.w + b.w);
            return Vec4(a.xyz() + d * ((r - a.w) / dist), r * 1.0001f);
        }

        u32 clusterBytes(const HierarchyCluster& c) { return c.vertexCount * static_cast<u32>(sizeof(Vertex)) + c.triangleCount * 4u; }
    }

    bool buildClusterPages(const MeshData& mesh, const ClusterHierarchy& h, ClusterPageSet& out, std::vector<u8>& pageData, u32 proxyTriangles)
    {
        out = {};
        pageData.clear();
        const u32 nc = static_cast<u32>(h.clusters.size()), ng = static_cast<u32>(h.groups.size());
        if (nc == 0) return false;

        // Proxy: the finest whole level under the triangle limit (the coarsest one if none is).
        {
            std::vector<u32> level, indices;
            for (u32 l = 0; l < h.levelCount; ++l)
            {
                selectClusterLevel(h, l, level);
                u64 triangles = 0;
                for (u32 c : level) triangles += h.clusters[c].triangleCount;
                if (triangles <= proxyTriangles || l + 1 == h.levelCount) break;
            }
            gatherClusterTriangles(h, level, indices);
            std::vector<u32> remap(mesh.vertices.size(), kClusterNone);
            for (u32& i : indices)
            {
                if (remap[i] == kClusterNone)
                {
                    remap[i] = static_cast<u32>(out.proxy.vertices.size());
                    out.proxy.vertices.push_back(mesh.vertices[i]);
                }
                i = remap[i];
            }
            out.proxy.indices = std::move(indices);
        }
        out.sourceVertices = static_cast<u32>(mesh.vertices.size());
        for (const Vertex& v : mesh.vertices) out.bounds.expand(v.position);
        const Vec3 center = out.bounds.center();
        f32 radius = 0.0f;
        for (const Vertex& v : mesh.vertices) radius = (std::max)(radius, (v.position - center).length());
        out.sphere = Vec4(center, radius);

        out.hierarchy.clusters        = h.clusters;
        out.hierarchy.groups          = h.groups;
        out.hierarchy.groupMembers    = h.groupMembers;
        out.hierarchy.levelCount      = h.levelCount;
        out.hierarchy.sourceTriangles = h.sourceTriangles;
        out.clusterPages.assign(nc, 0);
        out.groupPages.assign(ng, 0);

        u32 used = kClusterPageBytes;  // of the last page
        auto place = [&](u32 ci) {
            const HierarchyCluster& src = h.clusters[ci];
            const u32 bytes = clusterBytes(src);
            if (used + bytes > kClusterPageBytes)
            {
                out.pages.push_back({ Vec4(0, 0, 0, -1.0f), 0.0f, 0, 0, 0 });
                pageData.resize(out.pages.size() * static_cast<usize>(kClusterPageBytes), 0);
                used = 0;
            }
            const u32 page = static_cast<u32>(out.pages.size() - 1);
            u8* dst = pageData.data() + static_cast<usize>(page) * kClusterPageBytes + used;
            HierarchyCluster& c = out.hierarchy.clusters[ci];
            c.vertexOffset   = used / 4;
            c.triangleOffset = used / 4 + src.vertexCount * static_cast<u32>(sizeof(Vertex) / 4);
            for (u32 v = 0; v < src.vertexCount; ++v)
                std::memcpy(dst + v * sizeof(Vertex), &mesh.vertices[h.vertices[src.vertexOffset + v]], sizeof(Vertex));
            std::memcpy(dst + src.vertexCount * sizeof(Vertex), &h.triangles[src.triangleOffset], src.triangleCount * 4u);
            used += bytes;
            out.pages[page].usedBytes = used;
            out.clusterPages[ci] = page;
            return page;
        };

        for (u32 i = 0; i < nc; ++i)
        {
            if (h.clusters[i].group != kClusterNone) continue;
            const u32 p = place(i);
            out.pages[p].sphere = mergeSpheres(out.pages[p].sphere, h.clusters[i].lodSphere);
        }
        out.rootPages = static_cast<u32>(out.pages.size());
        if (out.rootPages == 0) return false;

        // Coarse to fine; inside a level in the order of the first parent, so children follow their parents.
        u32 levels = 0;
        for (const ClusterGroup& g : h.groups) levels = (std::max)(levels, g.level + 1);
        std::vector<std::vector<u32>> byLevel(levels);
        for (u32 g = 0; g < ng; ++g) byLevel[h.groups[g].level].push_back(g);
        std::vector<u32> position(ng, 0), key(ng, 0);
        u32 next = 1;
        for (u32 l = levels; l-- > 0;)
        {
            for (u32 g : byLevel[l])
            {
                key[g] = kClusterNone;
                for (u32 k = 0; k < h.groups[g].generatedCount; ++k)
                {
                    const u32 parent = h.clusters[h.groups[g].firstGenerated + k].group;
                    key[g] = (std::min)(key[g], parent == kClusterNone ? 0u : position[parent]);
                }
            }
            std::stable_sort(byLevel[l].begin(), byLevel[l].end(), [&](u32 a, u32 b) { return key[a] < key[b]; });
            for (u32 g : byLevel[l])
            {
                position[g] = next++;
                const ClusterGroup& group = h.groups[g];
                u32 first = kClusterNone, last = 0;
                for (u32 m = 0; m < group.memberCount; ++m)
                {
                    last = place(h.groupMembers[group.firstMember + m]);
                    if (first == kClusterNone) first = last;
                }
                if (first == kClusterNone || last > first + 1) return false;
                out.groupPages[g] = first | (last != first ? kClusterPageSpan : 0u);
                for (u32 p = first; p <= last; ++p)
                {
                    out.pages[p].sphere   = mergeSpheres(out.pages[p].sphere, group.lodSphere);
                    out.pages[p].maxError = (std::max)(out.pages[p].maxError, group.error);
                }
            }
        }

        // Dependencies: the pages of the groups that hold the clusters each group made.
        std::vector<std::vector<u32>> deps(out.pages.size());
        for (u32 g = 0; g < ng; ++g)
        {
            const u32 first = out.groupPages[g] & ~kClusterPageSpan, last = first + ((out.groupPages[g] & kClusterPageSpan) ? 1u : 0u);
            for (u32 k = 0; k < h.groups[g].generatedCount; ++k)
            {
                const u32 parent = h.clusters[h.groups[g].firstGenerated + k].group;
                if (parent == kClusterNone) continue;
                const u32 pf = out.groupPages[parent] & ~kClusterPageSpan, pl = pf + ((out.groupPages[parent] & kClusterPageSpan) ? 1u : 0u);
                for (u32 p = first; p <= last; ++p)
                    for (u32 q = pf; q <= pl; ++q)
                        if (q < p && q >= out.rootPages) deps[p].push_back(q);  // root pages are always there
            }
        }
        for (u32 p = 0; p < deps.size(); ++p)
        {
            std::sort(deps[p].begin(), deps[p].end());
            deps[p].erase(std::unique(deps[p].begin(), deps[p].end()), deps[p].end());
            out.pages[p].firstDependency = static_cast<u32>(out.dependencies.size());
            out.pages[p].dependencyCount = static_cast<u32>(deps[p].size());
            out.dependencies.insert(out.dependencies.end(), deps[p].begin(), deps[p].end());
        }
        return true;
    }

    void groupResidency(const ClusterPageSet& set, const std::vector<u8>& pageResident, std::vector<u8>& outGroups)
    {
        outGroups.resize(set.groupPages.size());
        for (usize g = 0; g < set.groupPages.size(); ++g)
        {
            const u32 p = set.groupPages[g] & ~kClusterPageSpan;
            outGroups[g] = pageResident[p] && (!(set.groupPages[g] & kClusterPageSpan) || pageResident[p + 1]) ? 1 : 0;
        }
    }

    bool validateClusterPages(const MeshData& mesh, const ClusterHierarchy& h, const ClusterPageSet& set, const std::vector<u8>& pageData, std::string& message)
    {
        if (pageData.size() != set.pages.size() * static_cast<usize>(kClusterPageBytes) || set.clusterPages.size() != h.clusters.size())
        {
            message = "page set does not match the hierarchy";
            return false;
        }
        for (u32 i = 0; i < h.clusters.size(); ++i)
        {
            const HierarchyCluster& a = h.clusters[i];
            const HierarchyCluster& b = set.hierarchy.clusters[i];
            const u8* page = pageData.data() + static_cast<usize>(set.clusterPages[i]) * kClusterPageBytes;
            bool same = (b.triangleOffset + b.triangleCount) * 4u <= kClusterPageBytes &&
                        std::memcmp(page + b.triangleOffset * 4u, &h.triangles[a.triangleOffset], a.triangleCount * 4u) == 0;
            for (u32 v = 0; same && v < a.vertexCount; ++v)
                same = std::memcmp(page + b.vertexOffset * 4u + v * sizeof(Vertex), &mesh.vertices[h.vertices[a.vertexOffset + v]], sizeof(Vertex)) == 0;
            if (!same)
            {
                message = std::format("cluster {} differs in its page", i);
                return false;
            }
        }
        for (u32 p = 0; p < set.pages.size(); ++p)
            for (u32 d = 0; d < set.pages[p].dependencyCount; ++d)
                if (set.dependencies[set.pages[p].firstDependency + d] >= p)
                {
                    message = std::format("page {} depends on a later page", p);
                    return false;
                }

        // Random residency: each page present with a probability per round, kept only if its dependencies are.
        std::vector<std::vector<u8>> residencies;
        u32 rng = 0x9E3779B9u;
        for (u32 percent : { 0u, 50u, 75u, 90u, 97u, 100u })
        {
            std::vector<u8> pages(set.pages.size(), 0);
            for (u32 p = 0; p < pages.size(); ++p)
            {
                rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
                bool in = p < set.rootPages || rng % 100u < percent;
                for (u32 d = 0; in && d < set.pages[p].dependencyCount; ++d) in = pages[set.dependencies[set.pages[p].firstDependency + d]] != 0;
                pages[p] = in ? 1 : 0;
            }
            groupResidency(set, pages, residencies.emplace_back());
        }
        std::vector<Vec3> positions(mesh.vertices.size());
        for (usize i = 0; i < positions.size(); ++i) positions[i] = mesh.vertices[i].position;
        const ClusterValidation v = validateClusterHierarchy(h, positions, mesh.indices, &residencies);
        u64 used = 0;
        for (const ClusterPage& p : set.pages) used += p.usedBytes;
        message = std::format("{} pages ({} root), {:.1f}% full, {:.1f} dependencies each, proxy {} triangles; {}", set.pages.size(), set.rootPages,
            100.0 * static_cast<f64>(used) / static_cast<f64>(pageData.size()), static_cast<f64>(set.dependencies.size()) / static_cast<f64>(set.pages.size()),
            set.proxy.indices.size() / 3, v.message);
        return v.ok;
    }
}
