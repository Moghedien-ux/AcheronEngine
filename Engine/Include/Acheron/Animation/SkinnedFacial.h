#pragma once

#include <Acheron/Animation/FacialRig.h>
#include <Acheron/Core/Types.h>
#include <Acheron/Math/Math.h>
#include <vector>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — Skinned Facial Evaluator
    //
    // Full character vertex stage: linear-blend skinning (4 joints/vertex) then
    // additive facial blendshapes. Produces final animated vertex positions for
    // faces/heads where skinning and morph targets combine.
    // ---------------------------------------------------------------------------

    class SkinnedFacialEvaluator final
    {
    public:
        // jointIndices / jointWeights: 4 entries per vertex.
        static std::vector<Vec3> evaluate(const std::vector<Vec3>& base,
                                          const std::vector<Mat4>& joints,
                                          const std::vector<u32>& jointIndices,
                                          const std::vector<f32>& jointWeights,
                                          const FacialRig& rig);
    };
}