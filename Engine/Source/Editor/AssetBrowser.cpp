#include <Acheron/Editor/AssetBrowser.h>

#include <algorithm>
#include <cctype>
#include <filesystem>

namespace acheron
{
    namespace
    {
        std::string lower(std::string s)
        {
            std::transform(s.begin(), s.end(), s.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return s;
        }

        std::string extension(const std::string& path)
        {
            const size_t dot = path.find_last_of('.');
            if (dot == std::string::npos) return {};
            return lower(path.substr(dot));
        }
    }

    AssetKind AssetBrowser::classify(const std::string& path) noexcept
    {
        const std::string ext = extension(path);
        if (ext == ".obj" || ext == ".gltf" || ext == ".glb" || ext == ".usda" || ext == ".fbx" || ext == ".mesh")
            return AssetKind::Mesh;
        if (ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".tga" || ext == ".hdr" || ext == ".dds" || ext == ".exr")
            return AssetKind::Texture;
        if (ext == ".achmat" || ext == ".mat" || ext == ".material")
            return AssetKind::Material;
        if (ext == ".achscene" || ext == ".achterrain")
            return AssetKind::Scene;
        if (ext == ".wav" || ext == ".ogg" || ext == ".mp3" || ext == ".flac")
            return AssetKind::Audio;
        if (ext == ".hlsl" || ext == ".hlsli" || ext == ".prism")
            return AssetKind::Shader;
        return AssetKind::Unknown;
    }

    const char* toString(AssetKind kind) noexcept
    {
        switch (kind)
        {
        case AssetKind::Mesh:     return "Mesh";
        case AssetKind::Texture:  return "Texture";
        case AssetKind::Material: return "Material";
        case AssetKind::Scene:    return "Scene";
        case AssetKind::Audio:    return "Audio";
        case AssetKind::Shader:   return "Shader";
        default:                  return "Unknown";
        }
    }

    void AssetBrowser::clear() noexcept
    {
        m_entries.clear();
    }

    void AssetBrowser::scan(const std::string& rootDir)
    {
        m_entries.clear();
        std::error_code ec;
        if (!std::filesystem::exists(rootDir, ec)) return;

        for (const auto& de : std::filesystem::recursive_directory_iterator(rootDir, ec))
        {
            if (ec) break;
            if (!de.is_regular_file(ec)) continue;

            AssetEntry e;
            e.path = de.path().string();
            e.name = de.path().filename().string();
            e.kind = classify(e.path);
            e.sizeBytes = static_cast<u64>(de.file_size(ec));
            m_entries.push_back(std::move(e));
        }
    }

    std::vector<AssetEntry> AssetBrowser::search(const std::string& query, AssetKind filter) const
    {
        const std::string q = lower(query);
        std::vector<AssetEntry> out;
        for (const AssetEntry& e : m_entries)
        {
            if (filter != AssetKind::Unknown && e.kind != filter) continue;
            if (!q.empty() && lower(e.name).find(q) == std::string::npos) continue;
            out.push_back(e);
        }
        return out;
    }
}