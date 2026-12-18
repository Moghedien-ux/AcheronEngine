#include <Acheron/Assets/CookedAssetStore.h>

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

    void CookedAssetStore::store(const std::string& name, const CookedMesh& mesh)
    {
        m_assets[name] = mesh;
    }

    bool CookedAssetStore::has(const std::string& name) const noexcept
    {
        return m_assets.find(name) != m_assets.end();
    }

    const CookedMesh* CookedAssetStore::find(const std::string& name) const noexcept
    {
        auto it = m_assets.find(name);
        return it != m_assets.end() ? &it->second : nullptr;
    }

    std::vector<std::string> CookedAssetStore::names() const noexcept
    {
        std::vector<std::string> out;
        out.reserve(m_assets.size());
        for (const auto& kv : m_assets) out.push_back(kv.first);
        return out;
    }

    std::vector<u8> CookedAssetStore::serialize() const
    {
        std::vector<u8> b;
        push<u32>(b, static_cast<u32>(m_assets.size()));
        for (const auto& kv : m_assets)
        {
            const std::string& name = kv.first;
            const std::vector<u8> cooked = CookPipeline::serialize(kv.second);
            push<u32>(b, static_cast<u32>(name.size()));
            b.insert(b.end(), name.begin(), name.end());
            push<u64>(b, static_cast<u64>(cooked.size()));
            b.insert(b.end(), cooked.begin(), cooked.end());
        }
        return b;
    }

    bool CookedAssetStore::deserialize(const std::vector<u8>& b)
    {
        size_t o = 0;
        u32 n = 0;
        if (!pull(b, o, n)) return false;
        m_assets.clear();
        for (u32 i = 0; i < n; ++i)
        {
            u32 nameLen = 0;
            if (!pull(b, o, nameLen) || o + nameLen > b.size()) return false;
            std::string name(reinterpret_cast<const char*>(b.data() + o), nameLen);
            o += nameLen;
            u64 cookedLen = 0;
            if (!pull(b, o, cookedLen) || o + cookedLen > b.size()) return false;
            std::vector<u8> cooked(b.begin() + o, b.begin() + o + cookedLen);
            o += static_cast<size_t>(cookedLen);
            CookedMesh m;
            if (!CookPipeline::deserialize(cooked, m)) return false;
            m_assets[name] = std::move(m);
        }
        return true;
    }
}