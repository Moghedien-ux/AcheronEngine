#pragma once

#include <Acheron/Content/CookPipeline.h>
#include <Acheron/Core/Types.h>
#include <string>
#include <unordered_map>
#include <vector>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — Cooked Asset Store
    //
    // Runtime cache of cooked meshes keyed by name. The cook pipeline produces
    // CookedMesh blobs; the store keeps them resident (and can serialize a
    // cooked package) so the runtime loads cooked data, not source meshes.
    // ---------------------------------------------------------------------------

    class CookedAssetStore final
    {
    public:
        void store(const std::string& name, const CookedMesh& mesh);
        [[nodiscard]] bool has(const std::string& name) const noexcept;
        [[nodiscard]] const CookedMesh* find(const std::string& name) const noexcept;
        [[nodiscard]] u32 count() const noexcept { return static_cast<u32>(m_assets.size()); }
        [[nodiscard]] std::vector<std::string> names() const noexcept;
        void clear() noexcept { m_assets.clear(); }

        // Serialize the whole store to a single blob (name + cooked mesh records).
        std::vector<u8> serialize() const;
        bool deserialize(const std::vector<u8>& bytes);

    private:
        std::unordered_map<std::string, CookedMesh> m_assets;
    };
}