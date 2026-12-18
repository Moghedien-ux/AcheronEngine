#include <Acheron/Content/CookPipeline.h>

#include <algorithm>
#include <cstring>

namespace acheron
{
    namespace
    {
        template <typename T>
        void push(std::vector<u8>& b, T v)
        {
            const u8* p = reinterpret_cast<const u8*>(&v);
            b.insert(b.end(), p, p + sizeof(T));
        }

        template <typename T>
        bool pull(const std::vector<u8>& b, size_t& o, T& v)
        {
            if (o + sizeof(T) > b.size()) return false;
            std::memcpy(&v, b.data() + o, sizeof(T));
            o += sizeof(T);
            return true;
        }
    }

    CookedMesh CookPipeline::cookUsd(const UsdMeshData& usd)
    {
        CookedMesh m;
        m.version = kVersion;
        m.vertexCount = static_cast<u32>(usd.points.size());
        m.indexCount = static_cast<u32>(usd.faceVertexIndices.size());
        m.vertices.reserve(usd.points.size() * 8u);
        m.indices = usd.faceVertexIndices;

        bool first = true;
        for (const Vec3& p : usd.points)
        {
            if (first) { m.boundsMin = p; m.boundsMax = p; first = false; }
            else
            {
                m.boundsMin = Vec3(std::min(m.boundsMin.x, p.x), std::min(m.boundsMin.y, p.y), std::min(m.boundsMin.z, p.z));
                m.boundsMax = Vec3(std::max(m.boundsMax.x, p.x), std::max(m.boundsMax.y, p.y), std::max(m.boundsMax.z, p.z));
            }
            // pos(3), normal(3) = +Y, uv(2) = 0
            m.vertices.push_back(p.x); m.vertices.push_back(p.y); m.vertices.push_back(p.z);
            m.vertices.push_back(0.0f); m.vertices.push_back(1.0f); m.vertices.push_back(0.0f);
            m.vertices.push_back(0.0f); m.vertices.push_back(0.0f);
        }
        return m;
    }

    std::vector<u8> CookPipeline::serialize(const CookedMesh& m)
    {
        std::vector<u8> b;
        b.reserve(32 + m.vertices.size() * sizeof(f32) + m.indices.size() * sizeof(u32));
        push<u32>(b, kMagic);
        push<u32>(b, m.version);
        push<u32>(b, m.vertexCount);
        push<u32>(b, m.indexCount);
        push<f32>(b, m.boundsMin.x); push<f32>(b, m.boundsMin.y); push<f32>(b, m.boundsMin.z);
        push<f32>(b, m.boundsMax.x); push<f32>(b, m.boundsMax.y); push<f32>(b, m.boundsMax.z);
        for (f32 v : m.vertices) push<f32>(b, v);
        for (u32 i : m.indices) push<u32>(b, i);
        return b;
    }

    bool CookPipeline::deserialize(const std::vector<u8>& b, CookedMesh& out)
    {
        size_t o = 0;
        u32 magic = 0, version = 0, vc = 0, ic = 0;
        if (!pull(b, o, magic) || magic != kMagic) return false;
        if (!pull(b, o, version) || version != kVersion) return false;
        if (!pull(b, o, vc) || !pull(b, o, ic)) return false;

        CookedMesh m;
        m.version = version;
        m.vertexCount = vc;
        m.indexCount = ic;
        if (!pull(b, o, m.boundsMin.x) || !pull(b, o, m.boundsMin.y) || !pull(b, o, m.boundsMin.z)) return false;
        if (!pull(b, o, m.boundsMax.x) || !pull(b, o, m.boundsMax.y) || !pull(b, o, m.boundsMax.z)) return false;

        m.vertices.resize(vc * 8u);
        for (u32 i = 0; i < vc * 8u; ++i) if (!pull(b, o, m.vertices[i])) return false;
        m.indices.resize(ic);
        for (u32 i = 0; i < ic; ++i) if (!pull(b, o, m.indices[i])) return false;

        out = std::move(m);
        return true;
    }
}