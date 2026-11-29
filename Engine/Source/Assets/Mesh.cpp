#include <Acheron/Assets/Mesh.h>
#include <algorithm>
#include <cmath>
#include <numeric>

namespace acheron
{
    void Mesh::setGeometry(std::vector<Vertex> vertices, std::vector<u32> indices)
    {
        m_vertices = std::move(vertices);
        m_indices  = std::move(indices);
        m_bvhNodes.clear();
        m_bvhTriIndices.clear();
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

    void Mesh::uploadToGpu(rhi::D3D12Device& device)
    {
        if (m_vertices.empty() || m_indices.empty()) return;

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
