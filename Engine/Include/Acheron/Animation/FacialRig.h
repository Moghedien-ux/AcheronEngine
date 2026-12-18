#pragma once

#include <Acheron/Core/Types.h>
#include <Acheron/Math/Math.h>
#include <string>
#include <unordered_map>
#include <vector>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — Facial Rig / Blendshape Evaluator
    //
    // Linear blendshape (morph target) stack for facial animation: named
    // shapes with per-vertex deltas and weights, evaluated as
    // base + sum(weight * delta) for fine facial secondary detail.
    // ---------------------------------------------------------------------------

    class FacialRig final
    {
    public:
        void setBase(const std::vector<Vec3>& baseVertices) noexcept;
        void addBlendshape(const std::string& name, std::vector<Vec3> deltas);
        void setWeight(const std::string& name, f32 weight) noexcept;
        [[nodiscard]] f32 weight(const std::string& name) const noexcept;

        // Evaluate the deformed vertex positions for the current weights.
        [[nodiscard]] std::vector<Vec3> evaluate() const;

        // Sum of weighted blendshape deltas only (without the base mesh).
        [[nodiscard]] std::vector<Vec3> deltas() const;

    private:
        struct Shape
        {
            std::vector<Vec3> deltas;
            f32 weight{ 0.0f };
        };

        std::vector<Vec3> m_base;
        std::unordered_map<std::string, Shape> m_shapes;
    };
}