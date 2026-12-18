#include <Acheron/RHI/ShaderPermutationDB.h>

#include <fstream>
#include <iterator>

namespace acheron::rhi
{
    namespace
    {
        constexpr u32 kMagic   = 0x31435041u; // "ACPC1"
        constexpr u32 kVersion = 1u;

        template <typename T>
        void writePod(std::ostream& os, const T& v)
        {
            os.write(reinterpret_cast<const char*>(&v), sizeof(T));
        }

        template <typename T>
        bool readPod(std::istream& is, T& v)
        {
            is.read(reinterpret_cast<char*>(&v), sizeof(T));
            return static_cast<bool>(is);
        }
    }

    bool ShaderPermutationDB::insert(const ShaderPermutationKey& key, std::vector<u8> bytecode)
    {
        auto it = m_entries.find(key);
        if (it != m_entries.end())
        {
            m_bytecodeBytes -= it->second.bytecode.size();
            it->second.bytecode = std::move(bytecode);
            m_bytecodeBytes += it->second.bytecode.size();
            return true;
        }
        m_bytecodeBytes += bytecode.size();
        m_entries.emplace(key, ShaderPermutation{ key, std::move(bytecode) });
        return true;
    }

    const std::vector<u8>* ShaderPermutationDB::find(const ShaderPermutationKey& key)
    {
        auto it = m_entries.find(key);
        if (it == m_entries.end())
        {
            ++m_misses;
            return nullptr;
        }
        ++m_hits;
        return &it->second.bytecode;
    }

    Result<void> ShaderPermutationDB::saveToFile(const std::string& path) const
    {
        std::ofstream os(path, std::ios::binary);
        if (!os)
            return std::unexpected("Failed to open pipeline cache for write: " + path);

        writePod(os, kMagic);
        writePod(os, kVersion);
        const u32 count = static_cast<u32>(m_entries.size());
        writePod(os, count);
        for (const auto& [key, perm] : m_entries)
        {
            writePod(os, key.shadingModel);
            writePod(os, key.renderPass);
            writePod(os, key.featureFlags);
            writePod(os, key.variant);
            const u32 n = static_cast<u32>(perm.bytecode.size());
            writePod(os, n);
            if (n > 0)
                os.write(reinterpret_cast<const char*>(perm.bytecode.data()), n);
        }
        if (!os)
            return std::unexpected("Failed while writing pipeline cache: " + path);
        return {};
    }

    Result<void> ShaderPermutationDB::loadFromFile(const std::string& path)
    {
        std::ifstream is(path, std::ios::binary);
        if (!is)
            return std::unexpected("Failed to open pipeline cache for read: " + path);

        u32 magic = 0, version = 0, count = 0;
        if (!readPod(is, magic) || magic != kMagic)
            return std::unexpected("Invalid pipeline cache magic: " + path);
        if (!readPod(is, version) || version != kVersion)
            return std::unexpected("Unsupported pipeline cache version: " + path);
        if (!readPod(is, count))
            return std::unexpected("Truncated pipeline cache header: " + path);

        std::unordered_map<ShaderPermutationKey, ShaderPermutation, ShaderPermutationKeyHash> loaded;
        loaded.reserve(count);
        for (u32 i = 0; i < count; ++i)
        {
            ShaderPermutationKey key{};
            u32 n = 0;
            if (!readPod(is, key.shadingModel) || !readPod(is, key.renderPass) ||
                !readPod(is, key.featureFlags) || !readPod(is, key.variant) || !readPod(is, n))
                return std::unexpected("Truncated pipeline cache entry: " + path);
            std::vector<u8> bytes(n);
            if (n > 0)
            {
                is.read(reinterpret_cast<char*>(bytes.data()), n);
                if (!is)
                    return std::unexpected("Truncated pipeline cache bytecode: " + path);
            }
            loaded.emplace(key, ShaderPermutation{ key, std::move(bytes) });
        }

        m_entries = std::move(loaded);
        m_bytecodeBytes = 0;
        for (const auto& [k, v] : m_entries) m_bytecodeBytes += v.bytecode.size();
        m_hits = 0;
        m_misses = 0;
        return {};
    }

    void ShaderPermutationDB::clear()
    {
        m_entries.clear();
        m_hits = 0;
        m_misses = 0;
        m_bytecodeBytes = 0;
    }
}