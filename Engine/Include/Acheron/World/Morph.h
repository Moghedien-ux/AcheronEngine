#pragma once
// T13.6: which morph targets of a mesh are up, and how far. Docs/Graphics/Phase13.md.
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/World/Components.h>
#include <string_view>

namespace acheron::world
{
    // One weight per target of the mesh: clips + component + scripts, kept in -1 .. 2. False = all of them are 0.
    bool morphWeights(const content::MeshAsset& mesh, const MorphComponent* set, const SkinnedMeshComponent* animated, std::vector<f32>& out);
    // The part that is set by hand ("Smile 0.5; Blink L 1").
    [[nodiscard]] f32 authoredMorph(const MorphComponent& c, std::string_view name);
    void authorMorph(MorphComponent& c, std::string_view name, f32 weight);  // 0 removes it
    void driveMorph(MorphComponent& c, std::string_view name, f32 weight);   // for scripts
    [[nodiscard]] f32 drivenMorph(const MorphComponent& c, std::string_view name);
    // Self-test: text, sums, normals of a bent sheet. Empty = fine.
    [[nodiscard]] std::string checkMorphs();
    // Self-test: a glTF file with two targets (one of them sparse) and a clip that moves them.
    [[nodiscard]] std::string checkMorphImport(content::AssetDatabase& assets);
}
