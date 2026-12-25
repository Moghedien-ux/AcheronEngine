#pragma once
// =====================================================================================
// T11.5: procedural trees. A skeleton (space colonisation, Runions et al. 2007, for broadleaf
// trees; whorls for conifers) becomes bark tubes and real leaf geometry with four levels of
// detail, and every vertex carries its place in the wind hierarchy (trunk, branch, leaf).
// Docs/Graphics/Phase11.md.
// =====================================================================================

#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/World/Scene.h>

namespace acheron::world
{
    struct TreeParams
    {
        bool conifer{ false };
        bool fern{ false };       // a rosette of `leaves` fronds, no wood
        u32 seed{ 1 };
        f32 height{ 11.0f };          // m
        f32 trunkHeight{ 3.0f };      // m without branches
        f32 trunkRadius{ 0.24f };     // m, above the root flare
        f32 crownRadius{ 4.0f };      // m
        u32 attractors{ 900 };        // points the branches grow towards
        u32 lobes{ 7 };               // clumps of the crown
        f32 step{ 0.3f };             // m per skeleton node
        f32 leafLength{ 0.2f }, leafWidth{ 0.12f };
        u32 leaves{ 8000 };           // at full detail (conifers: sprays of needles)
        f32 droop{ 0.0f };            // leaves and twigs hang (0 .. 1)
        u32 stems{ 1 };               // > 1: a shrub
    };

    [[nodiscard]] content::MeshData makeTree(const TreeParams& params);

    // The wind hierarchy of a vertex, in the magnitude of tangent.w (1 = none): branch sway, its phase, leaf flutter.
    [[nodiscard]] inline f32 packTreeWind(f32 sign, f32 branch, f32 phase, f32 leaf)
    {
        const auto q = [](f32 v, f32 m) { return static_cast<u32>((v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v) * m + 0.5f); };
        return (sign < 0.0f ? -1.0f : 1.0f) * static_cast<f32>(1u + (q(branch, 127.0f) | q(phase, 255.0f) << 7 | q(leaf, 127.0f) << 15));
    }

    // Builtin trees are made the first time a scene uses them. Call once a frame, before the renderer.
    void loadReferencedTrees(Scene& scene, content::AssetDatabase& assets);
    // The same for one mesh or material id; false = not a builtin tree.
    bool loadBuiltinTree(content::AssetDatabase& assets, u64 meshOrMaterial);
    // Self-test over the builtin trees: same seed same tree, valid indices, shrinking levels, wind weights. Empty = fine.
    [[nodiscard]] std::string checkBuiltinTrees();
}
