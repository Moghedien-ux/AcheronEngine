#pragma once

#include <Acheron/Core/Types.h>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace acheron::rhi
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — Shader Permutation Database & Pipeline Cache
    //
    // A cook/runtime cache that maps a compact permutation key (shading model +
    // render pass + feature flags) to compiled DXIL bytecode, persisted to a
    // `.achpipelinecache` blob. This is the tooling that lets a project ship a
    // pre-warmed pipeline cache (no runtime hitching) and share compiled
    // variants between the editor and packaged builds.
    // ---------------------------------------------------------------------------

    struct ShaderPermutationKey
    {
        u32 shadingModel{ 0 }; // Material::ShadingModel
        u32 renderPass{ 0 };   // GBuffer / Shadow / Outline / Forward ...
        u32 featureFlags{ 0 }; // instancing, alphaTest, doubleSided, ...
        u32 variant{ 0 };      // sub-variant / permutation index

        [[nodiscard]] bool operator==(const ShaderPermutationKey& o) const noexcept
        {
            return shadingModel == o.shadingModel && renderPass == o.renderPass &&
                   featureFlags == o.featureFlags && variant == o.variant;
        }
    };

    struct ShaderPermutationKeyHash
    {
        [[nodiscard]] usize operator()(const ShaderPermutationKey& k) const noexcept
        {
            u64 h = 1469598103934665603ull;
            auto mix = [&](u64 v) { h ^= v; h *= 1099511628211ull; };
            mix(k.shadingModel);
            mix(k.renderPass);
            mix(k.featureFlags);
            mix(k.variant);
            return static_cast<usize>(h);
        }
    };

    struct ShaderPermutation
    {
        ShaderPermutationKey key{};
        std::vector<u8>      bytecode;
    };

    class ShaderPermutationDB final
    {
    public:
        // Insert (or replace) a compiled permutation. Returns false on empty key set.
        bool insert(const ShaderPermutationKey& key, std::vector<u8> bytecode);

        // Lookup a permutation; updates hit/miss telemetry.
        [[nodiscard]] const std::vector<u8>* find(const ShaderPermutationKey& key);

        [[nodiscard]] usize size() const noexcept { return m_entries.size(); }
        [[nodiscard]] u64 hits() const noexcept { return m_hits; }
        [[nodiscard]] u64 misses() const noexcept { return m_misses; }
        [[nodiscard]] u64 bytecodeBytes() const noexcept { return m_bytecodeBytes; }

        // Persist / restore the whole cache (little-endian binary, magic "ACPC1").
        [[nodiscard]] Result<void> saveToFile(const std::string& path) const;
        [[nodiscard]] Result<void> loadFromFile(const std::string& path);

        void clear();

        [[nodiscard]] const std::unordered_map<ShaderPermutationKey, ShaderPermutation, ShaderPermutationKeyHash>&
        entries() const noexcept { return m_entries; }

    private:
        std::unordered_map<ShaderPermutationKey, ShaderPermutation, ShaderPermutationKeyHash> m_entries;
        u64 m_hits{ 0 };
        u64 m_misses{ 0 };
        u64 m_bytecodeBytes{ 0 };
    };
}