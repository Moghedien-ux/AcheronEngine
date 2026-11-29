#include <Acheron/Assets/Mesh.h>
#include <cmath>

namespace acheron
{
    void Mesh::setGeometry(std::vector<Vertex> vertices, std::vector<u32> indices)
    {
        m_vertices = std::move(vertices);
        m_indices  = std::move(indices);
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
