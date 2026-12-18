#pragma once

#include <Acheron/Core/Types.h>
#include <string>
#include <vector>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — Asset Browser
    //
    // Indexes a content directory (meshes, textures, materials, scenes, audio,
    // shaders), classifies by extension and supports case-insensitive search
    // and type filtering for the editor's asset browser.
    // ---------------------------------------------------------------------------

    enum class AssetKind : u8
    {
        Unknown = 0,
        Mesh,
        Texture,
        Material,
        Scene,
        Audio,
        Shader
    };

    struct AssetEntry
    {
        std::string path;
        std::string name;
        AssetKind kind{ AssetKind::Unknown };
        u64 sizeBytes{ 0 };
    };

    class AssetBrowser final
    {
    public:
        void scan(const std::string& rootDir);
        void clear() noexcept;

        [[nodiscard]] std::vector<AssetEntry> search(const std::string& query,
                                                     AssetKind filter = AssetKind::Unknown) const;
        [[nodiscard]] const std::vector<AssetEntry>& entries() const noexcept { return m_entries; }
        [[nodiscard]] u32 count() const noexcept { return static_cast<u32>(m_entries.size()); }

        static AssetKind classify(const std::string& path) noexcept;

    private:
        std::vector<AssetEntry> m_entries;
    };

    [[nodiscard]] const char* toString(AssetKind kind) noexcept;
}