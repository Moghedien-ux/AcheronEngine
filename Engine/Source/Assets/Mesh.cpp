#include <Acheron/Assets/Mesh.h>
#include <Acheron/Content/MeshOptimizer.h>
#include <algorithm>
#include <cmath>
#include <numeric>
#include <unordered_map>

namespace acheron
{
    static_assert(sizeof(Vertex) == 96, "Vertex size must match GpuVertex (96 bytes) in MeshletGBuffer.hlsl");

    void Mesh::setGeometry(std::vector<Vertex> vertices, std::vector<u32> indices)
    {
        m_vertices = std::move(vertices);
        m_indices  = std::move(indices);
        m_bvhNodes.clear();
        m_bvhTriIndices.clear();
        m_extraLodVertices.clear();
        m_meshlets.clear();
        m_meshletCullData.clear();
        m_meshletVertices.clear();
        m_meshletTriangles.clear();
        m_subMeshMeshletRanges.clear();
        calculateBounds();
        if (m_subMeshes.empty() && !m_indices.empty())
        {
            m_subMeshes.push_back(SubMesh{
                .name = m_name,
                .indexStart = 0,
                .indexCount = static_cast<u32>(m_indices.size()),
                .materialSlot = 0,
                .bounds = m_bounds
            });
        }
    }

    void Mesh::evaluateMorphedVertices(const std::vector<f32>& weights, std::vector<Vertex>& outVerts) const
    {
        outVerts = m_vertices;
        const usize nTargets = (std::min)(weights.size(), m_morphTargets.size());
        for (usize t = 0; t < nTargets; ++t)
        {
            const f32 w = weights[t];
            if (std::abs(w) < 1e-5f) continue;
            const auto& mt = m_morphTargets[t];
            const usize pCount = (std::min)(outVerts.size(), mt.positionDeltas.size());
            for (usize v = 0; v < pCount; ++v)
            {
                outVerts[v].position += mt.positionDeltas[v] * w;
            }
            const usize nCount = (std::min)(outVerts.size(), mt.normalDeltas.size());
            for (usize v = 0; v < nCount; ++v)
            {
                outVerts[v].normal += mt.normalDeltas[v] * w;
            }
        }
        for (auto& v : outVerts)
        {
            if (v.normal.lengthSq() > 1e-6f) v.normal = v.normal.normalized();
        }
    }

    void Mesh::buildTriangleBvh() const
    {
        m_bvhNodes.clear();
        m_bvhTriIndices.clear();
        const u32 triCount = static_cast<u32>(m_indices.size() / 3);
        if (triCount == 0 || m_vertices.empty()) return;

        m_bvhTriIndices.resize(triCount);
        std::iota(m_bvhTriIndices.begin(), m_bvhTriIndices.end(), 0u);

        std::vector<Vec3> centroids(triCount);
        for (u32 t = 0; t < triCount; ++t)
        {
            const u32 i0 = m_indices[t * 3 + 0];
            const u32 i1 = m_indices[t * 3 + 1];
            const u32 i2 = m_indices[t * 3 + 2];
            if (i0 < m_vertices.size() && i1 < m_vertices.size() && i2 < m_vertices.size())
            {
                centroids[t] = (m_vertices[i0].position + m_vertices[i1].position + m_vertices[i2].position) * (1.0f / 3.0f);
            }
        }

        m_bvhNodes.reserve(triCount * 2);
        m_bvhNodes.push_back(TriangleBvhNode{ .bounds = {}, .leftFirst = 0, .triCount = triCount });

        auto updateNodeBounds = [&](u32 nodeIdx) {
            auto& node = m_bvhNodes[nodeIdx];
            node.bounds = {};
            for (u32 i = 0; i < node.triCount; ++i)
            {
                const u32 t = m_bvhTriIndices[node.leftFirst + i];
                const u32 i0 = m_indices[t * 3 + 0];
                const u32 i1 = m_indices[t * 3 + 1];
                const u32 i2 = m_indices[t * 3 + 2];
                if (i0 < m_vertices.size() && i1 < m_vertices.size() && i2 < m_vertices.size())
                {
                    node.bounds.expand(m_vertices[i0].position);
                    node.bounds.expand(m_vertices[i1].position);
                    node.bounds.expand(m_vertices[i2].position);
                }
            }
        };

        auto subdivide = [&](auto&& self, u32 nodeIdx, u32 depth) -> void {
            updateNodeBounds(nodeIdx);
            const u32 count = m_bvhNodes[nodeIdx].triCount;
            if (count <= 4u || depth >= 22u) return;

            const Vec3 ext = m_bvhNodes[nodeIdx].bounds.max - m_bvhNodes[nodeIdx].bounds.min;
            int axis = 0;
            if (ext.y > ext.x) axis = 1;
            if (ext.z > (axis == 0 ? ext.x : ext.y)) axis = 2;

            const Vec3 center = m_bvhNodes[nodeIdx].bounds.center();
            const f32 splitPos = (axis == 0) ? center.x : (axis == 1 ? center.y : center.z);

            const u32 first = m_bvhNodes[nodeIdx].leftFirst;
            u32 i = first;
            u32 j = first + count - 1u;
            while (i <= j)
            {
                const Vec3& c = centroids[m_bvhTriIndices[i]];
                const f32 val = (axis == 0) ? c.x : (axis == 1 ? c.y : c.z);
                if (val < splitPos)
                {
                    ++i;
                }
                else
                {
                    std::swap(m_bvhTriIndices[i], m_bvhTriIndices[j]);
                    if (j == 0u) break;
                    --j;
                }
            }

            const u32 leftCount = i - first;
            if (leftCount == 0u || leftCount == count) return;

            const u32 leftChildIdx  = static_cast<u32>(m_bvhNodes.size());
            const u32 rightChildIdx = leftChildIdx + 1u;
            m_bvhNodes.push_back(TriangleBvhNode{ .bounds = {}, .leftFirst = first, .triCount = leftCount });
            m_bvhNodes.push_back(TriangleBvhNode{ .bounds = {}, .leftFirst = i,     .triCount = count - leftCount });
            m_bvhNodes[nodeIdx].leftFirst = leftChildIdx;
            m_bvhNodes[nodeIdx].triCount  = 0u;

            self(self, leftChildIdx,  depth + 1u);
            self(self, rightChildIdx, depth + 1u);
        };

        subdivide(subdivide, 0u, 0u);
    }

    bool Mesh::raycastTrianglesLocal(const Ray& localRay, f32 maxT, f32& outT, Vec3& outNormal) const
    {
        if (m_indices.size() < 3 || m_vertices.empty()) return false;
        if (m_bvhNodes.empty()) buildTriangleBvh();
        if (m_bvhNodes.empty()) return false;

        f32 bestT = maxT;
        bool hitAny = false;
        Vec3 bestN{ 0.0f, 1.0f, 0.0f };

        u32 stack[64];
        u32 sp = 0;
        stack[sp++] = 0u;

        while (sp > 0)
        {
            const auto& node = m_bvhNodes[stack[--sp]];
            f32 boxT = 0.0f;
            if (!localRay.intersectAABB(node.bounds, boxT) || boxT > bestT) continue;

            if (node.triCount > 0u)
            {
                for (u32 k = 0; k < node.triCount; ++k)
                {
                    const u32 t = m_bvhTriIndices[node.leftFirst + k];
                    const u32 i0 = m_indices[t * 3 + 0];
                    const u32 i1 = m_indices[t * 3 + 1];
                    const u32 i2 = m_indices[t * 3 + 2];
                    if (i0 >= m_vertices.size() || i1 >= m_vertices.size() || i2 >= m_vertices.size()) continue;

                    // Exact Moller-Trumbore ray-triangle intersection
                    const Vec3& v0 = m_vertices[i0].position;
                    const Vec3 e1  = m_vertices[i1].position - v0;
                    const Vec3 e2  = m_vertices[i2].position - v0;
                    const Vec3 h   = Vec3::cross(localRay.direction, e2);
                    const f32  a   = Vec3::dot(e1, h);
                    if (std::abs(a) < 1e-7f) continue;
                    const f32 f = 1.0f / a;
                    const Vec3 s = localRay.origin - v0;
                    const f32  u = f * Vec3::dot(s, h);
                    if (u < 0.0f || u > 1.0f) continue;
                    const Vec3 q = Vec3::cross(s, e1);
                    const f32  v = f * Vec3::dot(localRay.direction, q);
                    if (v < 0.0f || u + v > 1.0f) continue;
                    const f32 rayT = f * Vec3::dot(e2, q);
                    if (rayT > 1e-4f && rayT < bestT)
                    {
                        bestT = rayT;
                        const Vec3 n = Vec3::cross(e1, e2);
                        bestN = (n.lengthSq() > 1e-8f) ? n.normalized() : Vec3::unitY();
                        if (Vec3::dot(bestN, localRay.direction) > 0.0f) bestN = -bestN;
                        hitAny = true;
                    }
                }
            }
            else if (sp + 2 <= 64)
            {
                stack[sp++] = node.leftFirst;
                stack[sp++] = node.leftFirst + 1u;
            }
        }

        if (hitAny)
        {
            outT      = bestT;
            outNormal = bestN;
        }
        return hitAny;
    }

    void Mesh::calculateBounds()
    {
        m_bounds = {};
        for (const auto& v : m_vertices)
        {
            m_bounds.expand(v.position);
        }
    }

    void Mesh::calculateNormals()
    {
        for (auto& v : m_vertices) v.normal = Vec3::zero();

        for (usize i = 0; i + 2 < m_indices.size(); i += 3)
        {
            const u32 i0 = m_indices[i];
            const u32 i1 = m_indices[i + 1];
            const u32 i2 = m_indices[i + 2];
            if (i0 >= m_vertices.size() || i1 >= m_vertices.size() || i2 >= m_vertices.size()) continue;

            const Vec3 e1 = m_vertices[i1].position - m_vertices[i0].position;
            const Vec3 e2 = m_vertices[i2].position - m_vertices[i0].position;
            const Vec3 n  = Vec3::cross(e1, e2); // LH CW outward normal

            m_vertices[i0].normal += n;
            m_vertices[i1].normal += n;
            m_vertices[i2].normal += n;
        }

        for (auto& v : m_vertices)
        {
            v.normal = (v.normal.lengthSq() > kEpsilon * kEpsilon) ? v.normal.normalized() : Vec3::unitY();
        }
    }

    void Mesh::calculateTangents()
    {
        std::vector<Vec3> tan1(m_vertices.size(), Vec3::zero());
        std::vector<Vec3> tan2(m_vertices.size(), Vec3::zero());

        for (usize i = 0; i + 2 < m_indices.size(); i += 3)
        {
            const u32 i0 = m_indices[i];
            const u32 i1 = m_indices[i + 1];
            const u32 i2 = m_indices[i + 2];
            if (i0 >= m_vertices.size() || i1 >= m_vertices.size() || i2 >= m_vertices.size()) continue;

            const auto& v0 = m_vertices[i0];
            const auto& v1 = m_vertices[i1];
            const auto& v2 = m_vertices[i2];

            const Vec3 e1 = v1.position - v0.position;
            const Vec3 e2 = v2.position - v0.position;
            const Vec2 d1 = v1.texCoord - v0.texCoord;
            const Vec2 d2 = v2.texCoord - v0.texCoord;

            const f32 det = d1.x * d2.y - d2.x * d1.y;
            if (std::abs(det) < 1e-8f) continue;

            const f32 invDet = 1.0f / det;
            const Vec3 sdir{
                (d2.y * e1.x - d1.y * e2.x) * invDet,
                (d2.y * e1.y - d1.y * e2.y) * invDet,
                (d2.y * e1.z - d1.y * e2.z) * invDet
            };
            const Vec3 tdir{
                (d1.x * e2.x - d2.x * e1.x) * invDet,
                (d1.x * e2.y - d2.x * e1.y) * invDet,
                (d1.x * e2.z - d2.x * e1.z) * invDet
            };

            tan1[i0] += sdir; tan1[i1] += sdir; tan1[i2] += sdir;
            tan2[i0] += tdir; tan2[i1] += tdir; tan2[i2] += tdir;
        }

        for (usize i = 0; i < m_vertices.size(); ++i)
        {
            const Vec3& n = m_vertices[i].normal;
            Vec3 t = tan1[i] - n * Vec3::dot(n, tan1[i]);
            if (t.lengthSq() > 1e-8f)
            {
                t = t.normalized();
            }
            else
            {
                const Vec3 up = (std::abs(n.y) < 0.99f) ? Vec3::unitY() : Vec3::unitX();
                t = Vec3::cross(up, n).normalized();
            }
            const f32 handedness = (Vec3::dot(Vec3::cross(n, t), tan2[i]) < 0.0f) ? -1.0f : 1.0f;
            m_vertices[i].tangent = Vec4(t, handedness);
        }
    }

    void Mesh::buildMeshlets()
    {
        m_extraLodVertices.clear();
        m_meshlets.clear();
        m_meshletCullData.clear();
        m_meshletVertices.clear();
        m_meshletTriangles.clear();
        m_subMeshMeshletRanges.clear();

        if (m_vertices.empty() || m_indices.size() < 3) return;

        constexpr u32 kMaxMeshletVerts = 64u;
        constexpr u32 kMaxMeshletTris  = 124u;

        // Build per-submesh cluster hierarchy so each SubMesh preserves its material assignment
        struct Slice { u32 start; u32 count; AABB bounds; };
        std::vector<Slice> slices;
        if (m_subMeshes.empty())
        {
            slices.push_back(Slice{ 0u, static_cast<u32>(m_indices.size()), m_bounds });
        }
        else
        {
            slices.reserve(m_subMeshes.size());
            for (const auto& sm : m_subMeshes)
            {
                slices.push_back(Slice{
                    sm.indexStart,
                    sm.indexCount,
                    sm.bounds.isValid() ? sm.bounds : m_bounds
                });
            }
        }
        m_subMeshMeshletRanges.resize(slices.size());

        auto appendClustersForTriList = [&](
            const std::vector<Vertex>& vertSource,
            u32 vertPoolOffset,
            const std::vector<u32>& triIdxList,
            u32 lodLevel,
            u32 submeshIdx,
            f32 lodError,
            f32 parentError)
        {
            const u32 numTris = static_cast<u32>(triIdxList.size() / 3);
            if (numTris == 0 || vertSource.empty()) return;

            // Sort triangles along a compact 3D Morton / axis-sorted centroid order for tight spatial clusters
            struct TriSort { f32 key; u32 t; };
            AABB triBounds{};
            std::vector<Vec3> triCentroids(numTris);
            std::vector<u32> validTris;
            validTris.reserve(numTris);

            for (u32 t = 0; t < numTris; ++t)
            {
                const u32 i0 = triIdxList[t * 3 + 0];
                const u32 i1 = triIdxList[t * 3 + 1];
                const u32 i2 = triIdxList[t * 3 + 2];
                if (i0 >= vertSource.size() || i1 >= vertSource.size() || i2 >= vertSource.size()) continue;
                if (i0 == i1 || i1 == i2 || i0 == i2) continue;
                const Vec3 c = (vertSource[i0].position + vertSource[i1].position + vertSource[i2].position) * (1.0f / 3.0f);
                triCentroids[t] = c;
                triBounds.expand(c);
                validTris.push_back(t);
            }
            if (validTris.empty()) return;

            const Vec3 ext = triBounds.extents() * 2.0f;
            const Vec3 bMin = triBounds.min;
            const Vec3 invExt{
                ext.x > 1e-5f ? 1.0f / ext.x : 0.0f,
                ext.y > 1e-5f ? 1.0f / ext.y : 0.0f,
                ext.z > 1e-5f ? 1.0f / ext.z : 0.0f
            };
            auto expandBits = [](u32 v) -> u32 {
                v = (v * 0x00010001u) & 0xFF0000FFu;
                v = (v * 0x00000101u) & 0x0F00F00Fu;
                v = (v * 0x00000011u) & 0xC30C30C3u;
                v = (v * 0x00000005u) & 0x49249249u;
                return v;
            };
            std::sort(validTris.begin(), validTris.end(), [&](u32 a, u32 b) {
                auto morton = [&](u32 ti) -> u32 {
                    const Vec3& p = triCentroids[ti];
                    const u32 qx = std::clamp(static_cast<u32>((p.x - bMin.x) * invExt.x * 1023.0f), 0u, 1023u);
                    const u32 qy = std::clamp(static_cast<u32>((p.y - bMin.y) * invExt.y * 1023.0f), 0u, 1023u);
                    const u32 qz = std::clamp(static_cast<u32>((p.z - bMin.z) * invExt.z * 1023.0f), 0u, 1023u);
                    return (expandBits(qx) << 2) | (expandBits(qy) << 1) | expandBits(qz);
                };
                return morton(a) < morton(b);
            });

            std::vector<u32> vertUseStamp(vertSource.size(), 0u);
            std::vector<u8>  vertLocalSlot(vertSource.size(), 0u);
            u32 currentStamp = 1u;

            std::vector<u32> localVerts;
            std::vector<u32> packedTris;
            std::vector<Vec3> triNormals;
            localVerts.reserve(kMaxMeshletVerts);
            packedTris.reserve(kMaxMeshletTris);
            triNormals.reserve(kMaxMeshletTris);

            auto flushCluster = [&]() {
                if (packedTris.empty()) return;

                const u32 mIdx = static_cast<u32>(m_meshlets.size());
                const u32 vOff = static_cast<u32>(m_meshletVertices.size());
                const u32 tOff = static_cast<u32>(m_meshletTriangles.size());

                AABB clusterBox{};
                for (u32 gv : localVerts)
                {
                    m_meshletVertices.push_back(vertPoolOffset + gv);
                    clusterBox.expand(vertSource[gv].position);
                }
                for (u32 pt : packedTris) m_meshletTriangles.push_back(pt);

                const Vec3 center = clusterBox.isValid() ? clusterBox.center() : Vec3::zero();
                f32 radiusSq = 0.0f;
                for (u32 gv : localVerts)
                {
                    radiusSq = (std::max)(radiusSq, (vertSource[gv].position - center).lengthSq());
                }
                const f32 radius = std::sqrt(radiusSq) + 1e-4f;

                Vec3 avgN = Vec3::zero();
                for (const Vec3& tn : triNormals) avgN += tn;
                Vec4 cone{ 0.0f, 1.0f, 0.0f, 2.0f };
                if (avgN.lengthSq() > 1e-6f && !triNormals.empty())
                {
                    const Vec3 axis = avgN.normalized();
                    f32 minDot = 1.0f;
                    for (const Vec3& tn : triNormals)
                    {
                        minDot = (std::min)(minDot, Vec3::dot(tn, axis));
                    }
                    if (minDot > 0.10f)
                    {
                        const f32 sinHalf = std::sqrt((std::max)(0.0f, 1.0f - minDot * minDot));
                        cone = Vec4{ axis.x, axis.y, axis.z, (std::min)(0.985f, sinHalf + 0.02f) };
                    }
                }

                m_meshlets.push_back(GpuMeshlet{
                    .vertexOffset   = vOff,
                    .triangleOffset = tOff,
                    .vertexCount    = static_cast<u32>(localVerts.size()),
                    .triangleCount  = static_cast<u32>(packedTris.size()),
                    .lodLevel       = lodLevel,
                    .submeshIndex   = submeshIdx
                });
                m_meshletCullData.push_back(GpuMeshletCullData{
                    .boundSphere = Vec4{ center.x, center.y, center.z, radius },
                    .normalCone  = cone,
                    .lodMetrics  = Vec4{ lodError, parentError, radius, static_cast<f32>(mIdx) }
                });

                localVerts.clear();
                packedTris.clear();
                triNormals.clear();
                ++currentStamp;
                if (currentStamp == 0u)
                {
                    std::fill(vertUseStamp.begin(), vertUseStamp.end(), 0u);
                    currentStamp = 1u;
                }
            };

            for (u32 t : validTris)
            {
                const u32 i0 = triIdxList[t * 3 + 0];
                const u32 i1 = triIdxList[t * 3 + 1];
                const u32 i2 = triIdxList[t * 3 + 2];

                u32 neededVerts = 0u;
                if (vertUseStamp[i0] != currentStamp) ++neededVerts;
                if (vertUseStamp[i1] != currentStamp && i1 != i0) ++neededVerts;
                if (vertUseStamp[i2] != currentStamp && i2 != i0 && i2 != i1) ++neededVerts;

                if (packedTris.size() >= kMaxMeshletTris || localVerts.size() + neededVerts > kMaxMeshletVerts)
                {
                    flushCluster();
                }

                auto addOrGetVert = [&](u32 gv) -> u8 {
                    if (vertUseStamp[gv] != currentStamp)
                    {
                        vertUseStamp[gv] = currentStamp;
                        const u8 slot = static_cast<u8>(localVerts.size());
                        vertLocalSlot[gv] = slot;
                        localVerts.push_back(gv);
                        return slot;
                    }
                    return vertLocalSlot[gv];
                };

                const u8 l0 = addOrGetVert(i0);
                const u8 l1 = addOrGetVert(i1);
                const u8 l2 = addOrGetVert(i2);
                const u32 packed = static_cast<u32>(l0)
                    | (static_cast<u32>(l1) << 8u)
                    | (static_cast<u32>(l2) << 16u);
                packedTris.push_back(packed);

                const Vec3 e1 = vertSource[i1].position - vertSource[i0].position;
                const Vec3 e2 = vertSource[i2].position - vertSource[i0].position;
                const Vec3 n  = Vec3::cross(e1, e2); // LH CW outward normal
                if (n.lengthSq() > 1e-10f) triNormals.push_back(n.normalized());
            }
            flushCluster();
        };

        const u32 baseVertCount = static_cast<u32>(m_vertices.size());

        for (u32 si = 0; si < static_cast<u32>(slices.size()); ++si)
        {
            const Slice& sl = slices[si];
            const u32 firstMeshlet = static_cast<u32>(m_meshlets.size());
            if (sl.count < 3 || sl.start + sl.count > m_indices.size())
            {
                m_subMeshMeshletRanges[si] = { firstMeshlet, 0u, 1u };
                continue;
            }

            std::vector<u32> lod0Indices(
                m_indices.begin() + static_cast<std::ptrdiff_t>(sl.start),
                m_indices.begin() + static_cast<std::ptrdiff_t>(sl.start + sl.count));
            const u32 triCount = static_cast<u32>(lod0Indices.size() / 3);
            const f32 diag = (std::max)(0.05f, (sl.bounds.max - sl.bounds.min).length());

            SimplifiedMesh lod1{};
            SimplifiedMesh lod2{};
            bool hasLod1 = false;
            bool hasLod2 = false;

            if (triCount >= 240u && triCount <= 160000u)
            {
                // Extract compact vertex subset referenced by this submesh for fast QEM
                std::vector<Vertex> subVerts;
                std::vector<u32>    subIndices;
                subIndices.reserve(lod0Indices.size());
                std::unordered_map<u32, u32> vRemap;
                vRemap.reserve(triCount);
                for (u32 idx : lod0Indices)
                {
                    if (idx >= m_vertices.size()) continue;
                    auto it = vRemap.find(idx);
                    if (it == vRemap.end())
                    {
                        const u32 newId = static_cast<u32>(subVerts.size());
                        vRemap.emplace(idx, newId);
                        subVerts.push_back(m_vertices[idx]);
                        subIndices.push_back(newId);
                    }
                    else
                    {
                        subIndices.push_back(it->second);
                    }
                }

                if (subIndices.size() >= 720u)
                {
                    MeshLodOptions opt1{};
                    opt1.targetTriangleRatio = 0.50f;
                    opt1.maxCollapseError    = 0.25f;
                    opt1.weldByPosition      = (triCount <= 24000u);
                    opt1.maxIterations       = 250000u;
                    lod1 = MeshOptimizer::simplify(subVerts, subIndices, opt1);
                    if (!lod1.vertices.empty() && lod1.indices.size() >= 9 && lod1.indices.size() < subIndices.size())
                    {
                        hasLod1 = true;
                        if (triCount >= 600u && lod1.indices.size() >= 60u)
                        {
                            MeshLodOptions opt2{};
                            opt2.targetTriangleRatio = 0.22f;
                            opt2.maxCollapseError    = 0.50f;
                            opt2.weldByPosition      = opt1.weldByPosition;
                            opt2.maxIterations       = 200000u;
                            lod2 = MeshOptimizer::simplify(subVerts, subIndices, opt2);
                            if (!lod2.vertices.empty() && lod2.indices.size() >= 9 && lod2.indices.size() < lod1.indices.size())
                            {
                                hasLod2 = true;
                            }
                        }
                    }
                }
            }

            const f32 err1 = (std::max)(diag * 0.0045f, 0.015f);
            const f32 err2 = (std::max)(diag * 0.0140f, err1 * 2.4f);

            // Emit LOD 0 (always references m_vertices at offset 0)
            appendClustersForTriList(
                m_vertices, 0u, lod0Indices, 0u, si,
                0.0f, hasLod1 ? err1 : 1e30f);

            u32 lodCount = 1u;
            if (hasLod1)
            {
                const u32 lod1PoolOff = baseVertCount + static_cast<u32>(m_extraLodVertices.size());
                m_extraLodVertices.insert(m_extraLodVertices.end(), lod1.vertices.begin(), lod1.vertices.end());
                appendClustersForTriList(
                    lod1.vertices, lod1PoolOff, lod1.indices, 1u, si,
                    err1, hasLod2 ? err2 : 1e30f);
                ++lodCount;
            }
            if (hasLod2)
            {
                const u32 lod2PoolOff = baseVertCount + static_cast<u32>(m_extraLodVertices.size());
                m_extraLodVertices.insert(m_extraLodVertices.end(), lod2.vertices.begin(), lod2.vertices.end());
                appendClustersForTriList(
                    lod2.vertices, lod2PoolOff, lod2.indices, 2u, si,
                    err2, 1e30f);
                ++lodCount;
            }

            m_subMeshMeshletRanges[si] = SubMeshMeshletRange{
                .firstMeshlet = firstMeshlet,
                .meshletCount = static_cast<u32>(m_meshlets.size()) - firstMeshlet,
                .lodCount     = lodCount
            };
        }
    }

    SubMeshMeshletRange Mesh::subMeshMeshletRange(u32 submeshIdx) const noexcept
    {
        if (submeshIdx < m_subMeshMeshletRanges.size()) return m_subMeshMeshletRanges[submeshIdx];
        if (!m_subMeshMeshletRanges.empty()) return m_subMeshMeshletRanges[0];
        return { 0u, static_cast<u32>(m_meshlets.size()), 1u };
    }

    D3D12_GPU_VIRTUAL_ADDRESS Mesh::meshletVertexPoolGpuAddress() const noexcept
    {
        if (m_meshletVertexPoolBuffer.isValid()) return m_meshletVertexPoolBuffer.gpuAddress();
        return m_vertexBuffer.gpuAddress();
    }

    void Mesh::uploadToGpu(rhi::D3D12Device& device)
    {
        if (m_vertices.empty() || m_indices.empty()) return;

        if (m_meshlets.empty()) buildMeshlets();

        const std::wstring wName(m_name.begin(), m_name.end());
        m_vertexBuffer.createStatic(device,
            m_vertices.data(),
            static_cast<u64>(m_vertices.size()) * sizeof(Vertex),
            D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
            wName + L"_VB");

        m_indexBuffer.createStatic(device,
            m_indices.data(),
            static_cast<u64>(m_indices.size()) * sizeof(u32),
            D3D12_RESOURCE_STATE_INDEX_BUFFER | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
            wName + L"_IB");

        if (!m_meshlets.empty() && !m_meshletVertices.empty() && !m_meshletTriangles.empty())
        {
            if (!m_extraLodVertices.empty())
            {
                std::vector<Vertex> combinedVerts;
                combinedVerts.reserve(m_vertices.size() + m_extraLodVertices.size());
                combinedVerts.insert(combinedVerts.end(), m_vertices.begin(), m_vertices.end());
                combinedVerts.insert(combinedVerts.end(), m_extraLodVertices.begin(), m_extraLodVertices.end());
                m_meshletVertexPoolBuffer.createStatic(device,
                    combinedVerts.data(),
                    static_cast<u64>(combinedVerts.size()) * sizeof(Vertex),
                    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                    wName + L"_MeshletVPool");
            }
            m_meshletBuffer.createStatic(device,
                m_meshlets.data(),
                static_cast<u64>(m_meshlets.size()) * sizeof(GpuMeshlet),
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                wName + L"_Meshlets");
            m_meshletCullBuffer.createStatic(device,
                m_meshletCullData.data(),
                static_cast<u64>(m_meshletCullData.size()) * sizeof(GpuMeshletCullData),
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                wName + L"_MeshletCull");
            m_meshletVertBuffer.createStatic(device,
                m_meshletVertices.data(),
                static_cast<u64>(m_meshletVertices.size()) * sizeof(u32),
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                wName + L"_MeshletVerts");
            m_meshletTriBuffer.createStatic(device,
                m_meshletTriangles.data(),
                static_cast<u64>(m_meshletTriangles.size()) * sizeof(u32),
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                wName + L"_MeshletTris");
        }
    }

    D3D12_VERTEX_BUFFER_VIEW Mesh::vertexBufferView() const noexcept
    {
        D3D12_VERTEX_BUFFER_VIEW view{};
        view.BufferLocation = m_vertexBuffer.gpuAddress();
        view.SizeInBytes    = static_cast<UINT>(m_vertexBuffer.byteSize());
        view.StrideInBytes  = sizeof(Vertex);
        return view;
    }

    D3D12_INDEX_BUFFER_VIEW Mesh::indexBufferView() const noexcept
    {
        D3D12_INDEX_BUFFER_VIEW view{};
        view.BufferLocation = m_indexBuffer.gpuAddress();
        view.SizeInBytes    = static_cast<UINT>(m_indexBuffer.byteSize());
        view.Format         = DXGI_FORMAT_R32_UINT;
        return view;
    }
}
